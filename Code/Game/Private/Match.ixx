export module Game:Match;

import Core;
import Core.glm;
import Core.Camera;
import Core.Rect;  // the labels job's captured viewport
import Core.GameHud; // the labels job's kept scratch (HudWorldLabel, HudPopup)
import Threading;  // JobCounter (the labels job)
import Entity;
import Force;
import Input;
import Nav;
import RendererVK; // ShadowParams (the game's shadow preset)
import Settings;
import :GameCamera;
import :Faction;
import :Player;
import :Ship;
import :Structures;
import :Npc;
import :Sound;

// The match orchestrator: the world, the player, the structures and the camera. MUST be a stack local in main()
// (it holds EntityPtrs and Force handles). Ticks: update(dt) is the authority tick; updateWindowed() is camera, input and HUD.
// See Docs/Context/Game/CONTEXT.md.
export enum class EPvpMap : uint8
{
    Lane,
    WideLane,
    Chokepoints,
    Circle,
    Count,
};
export constexpr const char* pvpMapName(EPvpMap map)
{
    switch (map)
    {
    case EPvpMap::Lane:        return "Lane";
    case EPvpMap::WideLane:    return "Wide lane";
    case EPvpMap::Chokepoints: return "Chokepoints";
    case EPvpMap::Circle:      return "Circle";
    default:                   return "?";
    }
}

export class GameMatch final
{
public:
    // PvP: one Force team per client. Co-op: every player on team 0 around one Base. See Modes.md and Pvp.md.
    explicit GameMatch(bool enabled, bool coop = false);
    ~GameMatch();

    void spawnWorld();
    // PvP team setup from the lobby: the team count and the roster's picks (clientId, team; 0 = the server).
    // Call before spawnWorld on the authority; a late joiner is seated on the least-populated team.
    void setLobbyTeams(uint8 numTeams, oc::span<const oc::pair<uint32, uint8>> picks);
    void setPvpMap(EPvpMap map) { m_pvpMap = map; }
    // The player and camera only, before the physics step (direct body setters).
    void updatePlayer(float deltaSec);
    // The rest of the game tick, after the spatial and begin-frame joins. Spawns and spatial queries are legal here.
    void update(float deltaSec);
    void updateWindowed(Camera& camera, float deltaSec);
    // Detach camera: the fly camera owns the view, and updateWindowed takes no game input.
    bool cameraDetached() const { return m_player.cameraDetached(); }

    // Co-op is the sandbox world (procedural terrain); PvP uses the flat maps.
    bool sandboxWorld() const { return m_sandboxWorld; }
    // Player start on the ground under anchor, and the camera direction. Call before spawnWorld.
    void setWorldAnchor(const glm::vec3& anchor, const glm::vec3& dir)
    {
        m_worldAnchor = anchor;
        m_worldAnchorDir = dir;
    }
    // Relative mouse mode for the third-person look; off in the build UI except while MMB turns the camera.
    bool wantsMouseCapture() const
    {
        return m_enabled && m_sandboxWorld && !m_player.cameraDetached() && (!m_buildUi || m_mmbDown);
    }

    bool enabled() const { return m_enabled; }
    // Points where the terrain and tree colliders must exist (the players' bodies and the Base). Writes at most
    // maxPoints; 0 outside the sandbox world.
    int physicsFocus(glm::vec3* out, int maxPoints) const;
    // The App's coarse ground height, for places with no collider.
    void setGroundSource(float (*source)(float x, float z, float fallback))
    {
        m_structures.setGroundSource(source);
        Globals::settings.game.unitParams.farGround = m_sandboxWorld ? source : nullptr;
    }
    // The App's tree and rock survey. It is readable at one point of the frame only (see surveyHarvest); answers arrive one frame later.
    void setHarvestSource(StructureSystem::HarvestSource source) { m_structures.setHarvestSource(source); }
    void surveyHarvest();

    // Profiling scenario (`--scenario`): loads the save, then orders every own-team unit to the other team's Base. Authority only.
    bool runScenario(oc::string_view savePath);

    // Multiplayer: the server runs the sim; see Docs/Context/Game/Sync.md.
    void onClientJoined(uint32 clientId); // main.cpp routes the manager callbacks here (server)
    void onClientLeft(uint32 clientId);

    // Network game events, forwarded by main's single hook. GameMatch must NOT install its own: it is built inside a dispatch.
    void handleNetEvent(oc::string_view name);

    // Shared pause, from any player. The authority applies it and broadcasts GPz.
    void requestPause(bool paused);
    bool isPaused() const { return m_paused; }

    // True while Esc still has an in-game meaning; main opens the escape menu only when this is false.
    void applyPause(bool paused);
    bool m_paused = false;

    bool escWouldCancel() const
    {
        return m_wallPlacing || m_cablePainting || m_areaDragging || m_upgradeDragging
            || m_buildSelection >= 0 || m_buildCategory >= 0 || m_mode != EPlayerMode::Select;
    }

private:
    struct Aim
    {
        bool valid = false;
        bool affordable = false;
        glm::vec3 pos{ 0.0f }; // the snapped ground point
        EStructureType type = EStructureType::Emitter;
        StructureSystem::EBaseFit base = StructureSystem::EBaseFit::Ok;
        StructureSystem::EGroundFit ground = StructureSystem::EGroundFit::Ok;
        bool ship = false;
        glm::vec3 local{ 0.0f };
    };
    // Interaction modes; see Hotbar.md.
    enum class EPlayerMode : uint8 { Build, Delete, Upgrade, Select };

    Aim computeAim(const Camera& camera, EStructureType type) const;
    // A road cell over water becomes a Bridge piece (the ghost and the paint stroke use it too).
    EStructureType roadPieceAt(EStructureType armed, const glm::vec3& snapped) const;
    struct SurveyProbe
    {
        glm::vec2 centre{ 0.0f };
        float radius = 0.0f;
        bool wanted = false; // asked this frame
        bool known = false;  // records is the answer for (centre, radius)
        oc::vector<StructureSystem::SurveyRecord> records;
    };
    SurveyProbe m_survey;
    // The records in the circle, or null while the answer is pending (the circle is then asked for).
    const oc::vector<StructureSystem::SurveyRecord>* askSurvey(const glm::vec2& centre, float radius);
    // Area box for Field / Mine / Timber (see Areas.md).
    bool m_areaDragging = false;
    bool m_areaErase = false;
    glm::ivec2 m_areaStart{ 0 };
    void updateAreaPaint(const Camera& camera, EStructureType armed, bool confirmEdge, bool cancelEdge);
    void requestAreaOp(const StructureSystem::AreaOp& op);
    void sendAreaOp(const StructureSystem::AreaOp& op) const; // GAr, to every client
    void sendAllAreas() const;                                // every tile as GAr row runs (a join, a load)
    // The build input's second HUD line.
    oc::string m_frameBuildNote;
    oc::string m_shownBuildNote;
    void showBuildNote();
    // Sandbox ground test on a snapped position (always true on the flat maps). p.y = the stand height.
    bool fitGround(EStructureType type, glm::vec3& p, const glm::quat& rot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f)) const;
    const char* m_frameBuildReason = "";
    const char* m_shownBuildReason = "";
    // Cursor ray vs colliders and ground. onDeck is set when the ship's deck is hit first.
    bool aimGroundPoint(const Camera& camera, glm::vec3& outPos, bool* onDeck = nullptr) const;
    void refreshBuildHotbar(); // repopulates slot labels/counts/hover cards for the current grid level
    // Hover cards, rebuilt once per real second.
    oc::string m_typeCards[(int)EStructureType::Count];
    double m_typeCardTime = -1.0; // real-clock stamp of the last rebuild (< 0 = never built)
    void updateModeSwitching();
    // The windowed tick's input half. Skipped while the camera is detached.
    void updateGameInput(const Camera& camera);
    void updateBuildMode(const Camera& camera, bool confirmEdge, bool cancelEdge);
    void disarmBuild(); // drop the armed item + any half-finished two-click flow (RMB / Esc)
    void activateSlot(int slot); // grid hotkey OR click on the drawn slot: category / item / Delete / Cancel / Back
    void activateTab(int page);  // the sandbox world's tab strip: a click on a page tab
    void cancelOneLevel();       // Esc, Tab: two-click step -> armed item -> page/mode, one per press
    // Cable painting. The newest cell is held back one step, so a cable of another medium ahead can become a Crossing.
    void updateCablePlacement(const Camera& camera, EStructureType armed, bool confirmEdge);
    void placeCableLine(EStructureType armed, const glm::vec3& from, const glm::vec3& to);
    void finishCableStroke(EStructureType armed); // release / RMB cancel: lands the held cell, ends the stroke
    void updateDeleteMode(const Camera& camera, bool confirmEdge);
    // THE UPGRADE MODE (U, Tiers.md): a box dragged over tiles starts upgrade sites (Shift: cancels them) on the filter's
    // types; every own building near the cursor shows its tier as a coloured square.
    void updateUpgradeMode(const Camera& camera, bool confirmEdge);
    enum class EUpgradeFilter : uint8 { All, Walls, Guns, Buildings, Count };
    EUpgradeFilter m_upgradeFilter = EUpgradeFilter::All;
    bool m_upgradeDragging = false;
    bool m_upgradeCancel = false;     // the drag started with Shift
    bool m_upgradeFromPage = false;   // U opened it from a build page: U goes back there
    glm::ivec2 m_upgradeStart{ 0 };
    oc::vector<uint32> m_upgradeIds;  // scratch: the box's structures
    void updateSelectMode(const Camera& camera, bool confirmEdge, bool rmbEdge);
    // Shared click-to-select (Select mode, and Build mode wherever the click can't place).
    void updateSelectionClick(const Camera& camera, bool confirmEdge, bool allowPick);
    int hoveredStructure(const Camera& camera) const; // structure index under the cursor, or -1
    EStructureType armedType() const; // the type on the build ghost; Count = nothing armed
    // The Beacon comes first in the sandbox world: nothing else can be built until it stands.
    bool beaconFirst() const;
    bool m_beaconFirstWas = false;
    uint32 m_labelsHoverId = 0; // the structure under the aim this frame (0 = none)
    void setMode(EPlayerMode mode);
    // World labels: a job submitted at the end of the game tick (see Labels.md).
    void buildWorldLabels();
    void submitWorldLabels(float deltaSec);
    float m_labelsDelta = 0.0f;
    // Problem badge over an own-team structure (nullptr = none).
    const char* structureWarning(int index, glm::vec3& color) const;
    Camera m_labelsCamera;
    Rect m_labelsViewport;
    bool m_labelsCameraValid = false;
    JobCounter m_labelsCounter;
    float m_labelCommonToughness = 0.0f; // smoothed scale that unit bars are judged on (0 = none seen)
    oc::vector<Entity*> m_labelUnits; // one job in flight; not a thread_local (the job may park)
    oc::vector<HudWorldLabel> m_labelsScratch; // built by the job, then swapped with GameHud's list
    HudPopup m_labelsPopup;
public:
    void joinWorldLabels(); // main.cpp, right before ui.update
private:
    void updateHud();
    void tickBaseHealing(float deltaSec);
    void tickMedicHealing(float deltaSec);
    void tickPlayerMelee(float deltaSec);
    // Staff beam (sandbox, LMB held): a light cone along the aim. The authority's own player only.
    void tickStaffBeam(float deltaSec);
    bool m_beamHeld = false;
    glm::vec3 m_beamDir{ 0.0f, 0.0f, -1.0f };
    // Barracks units follow their team's nearest player (authority, every 0.5 s); see Units.md.
    void tickFollowers(float deltaSec);
    float m_followTimer = 0.0f;
    // The ship (sandbox, authority). See Ship.md.
    GameShip m_ship;
    bool m_piloting = false;
    bool m_shipKeyWasDown = false;
    // Rally flag (see Units.md): an F tap sets it at the crosshair, a held F clears it.
    bool m_rallyActive = false;
    glm::vec3 m_rallyPos{ 0.0f };
    EntityPtr m_rallyMarker;
    double m_fPressTime = 0.0;
    bool m_fHoldFired = false;
    bool m_fTapPending = false;
    void onFTap(const Camera& camera);
    void setRally(bool active, const glm::vec3& pos);
    bool m_landKeyWasDown = false;
    bool m_helmSeated = false;
    uint32 m_shipBoxRevision = ~0u;
    const char* m_shipNote = nullptr;
    float m_shipNoteTimer = 0.0f;
    // The ship of `type` at that pose, and its deck's layout to the structures. The start, and a load of another type.
    void spawnShip(EShipType type, const glm::vec3& deckPos, float yaw);
    void tickShip(float deltaSec);
    // THE LADDER LIFT (Walkway.md): the player who walks into a ladder (StructureSystem::ladders) is carried to its other
    // end - seated on the way (setSeat), the keys off. After tickShip, which clears the seat when not at the helm.
    void tickLadderLift(float deltaSec);
    struct LadderLift { bool active = false; glm::vec3 from{ 0.0f }, to{ 0.0f }; float t = 0.0f, duration = 1.0f; };
    LadderLift m_ladderLift;
    glm::vec3 m_ladderLastFeet{ 0.0f };
    float m_ladderCooldown = 0.0f; // s after a lift before another one starts (the player steps off first)
    void updateShipHud();
    // Landing site near `at` for `turns` quarter turns. nullptr = it can land there (outCentre); else the reason.
    const char* shipLandingSite(const glm::vec3& at, int turns, glm::vec3& outCentre) const;
    void toggleShipLanding();
    // Landing placement at the helm (see Ship.md).
    void updateLandPlacement(const Camera& camera, bool confirmEdge, bool rmbEdge);
    void drawShipFootprint(const glm::vec3& centre, int turns, uint32 color) const;
    bool m_landPlacing = false;
    int m_landPlaceTurns = 0;
    bool m_landRotKeyWasDown[2] = {};
    glm::vec3 m_landCacheAt{ FLT_MAX };  // the last site tested (snapped centre) + turns, and the answer
    int m_landCacheTurns = -1;
    glm::vec3 m_landCacheCentre{ 0.0f };
    const char* m_landCacheWhy = nullptr;
    bool m_hasShipHome = false;
    glm::vec3 m_shipHome{ 0.0f };
    int m_shipHomeTurns = 0;
    void requestShipPlace(EStructureType type, const glm::vec3& local, int turn = 0); // turn: a rotated placement (eighths, relative to the ship)
    void drawShipGhost(EStructureType type, const glm::vec3& local, uint32 color) const;
    // Where a wave marches: the nearest own building on land from origin, else the ground under the ship.
    glm::vec3 waveTargetFrom(const glm::vec3& origin) const;
    void requestPlace(EStructureType type, const glm::vec3& pos, const glm::vec3& facing);
    void requestDemolish(uint32 id);
    void requestSetRoute(uint32 id, oc::span<const glm::vec3> points); // barracks waypoints
    void sendRoute(int index); // server: GRt broadcast (mirror + join replay)
    void requestSetUnitType(uint32 id, uint8 unitType); // barracks: the produced unit type (popup)
    // THE TIERS: start upgrade sites on own buildings, or cancel them (the upgrade mode's box, the popup's last button; GqT
    // from a client).
    static constexpr int c_upgradeIdsPerEvent = 200;
    void requestUpgrade(oc::span<const uint32> ids, bool cancel);
    // The selection popup's upgrade button: its index (after the barracks' or the store's buttons), -1 = none. The same
    // test builds the popup (MatchLabels) and resolves its clicks (updateWindowed).
    int upgradeButtonIndex(int structure) const;
    void sendUnitType(int index); // server: GBu broadcast (mirror + join replay)
    void sendStructurePlaced(int index);
    void sendStats();
    // Nav feed (authority): obstacles and sources for the flow fields, as a post-update job. See Nav CONTEXT.md.
    void submitNavFeed(float deltaSec);
    void gatherNavFeed(float deltaSec); // one slice of the unit sweep per frame; publishes at the cycle end
    // Save and load (F9 / F10, authority or single player). See SaveLoad.md.
    void saveGame();
    void loadGame(oc::string_view path = {}); // empty = the F10 path
    // Co-op trickle state: queued spawns, so an F9 during a wave keeps them.
    void saveTrickle(AssetNode& root) const;
    void loadTrickle(const AssetNode& root);

    // Tuning lives in Globals::settings.game.match (persists across matches).
    GameMatchSettings& m_settings = Globals::settings.game.match;
    GamePlayer m_player;
    GameCamera m_camera;
    ShadowParams m_sandboxShadowParams; // restored in ~GameMatch
    glm::vec3 m_savedTeamColors[2]{};   // restored in ~GameMatch
    float m_savedBakeHeight = Globals::settings.forceSystem.bakeSampleHeight;
    StructureSystem m_structures;
    NpcSystem m_npcs;
    GameSound m_sound;

    EntityPtr m_ground;
    uint32 m_blastPuff = UINT32_MAX;
    oc::vector<Nav::NavObstacle> m_wallObstacles;
    oc::vector<Nav::NavObstacle> m_navObstacles;
    oc::vector<Nav::NavSource> m_navSources[Nav::MaxTeams];
    // Unit sources are culled per cell hash (see gatherNavFeed).
    // Friendly unit clusters as extra SIM LOD focus points, refreshed every 0.25 s.
    float m_focusClusterTimer = 0.0f;
    oc::vector<glm::vec3> m_focusClusters;
    // Shield bubble spheres as SIM LOD zones, refreshed on the cluster timer.
    oc::vector<glm::vec4> m_fieldZones;
    // SIM LOD zones as published: the field zones plus the Base area.
    oc::vector<glm::vec4> m_simLodZones;
    // Flat open-addressing map of team bits per nav cell; clear() only resets the slots.
    struct NavCellTeamMap
    {
        struct Entry { uint64 key = 0; uint8 teams = 0; bool used = false; };
        oc::vector<Entry> table;
        uint32 count = 0;

        static uint32 slotOf(uint64 key, size_t size) // splitmix64 finalizer
        {
            key ^= key >> 30; key *= 0xbf58'476d'1ce4'e5b9ull;
            key ^= key >> 27; key *= 0x94d0'49bb'1331'11ebull;
            return uint32(key ^ (key >> 31)) & uint32(size - 1);
        }
        uint8 find(uint64 key) const
        {
            if (table.empty())
                return 0;
            for (uint32 s = slotOf(key, table.size());; s = (s + 1) & uint32(table.size() - 1))
            {
                if (!table[s].used)
                    return 0;
                if (table[s].key == key)
                    return table[s].teams;
            }
        }
        void orTeams(uint64 key, uint8 bits)
        {
            if ((count + 1) * 2 > table.size())
                grow();
            for (uint32 s = slotOf(key, table.size());; s = (s + 1) & uint32(table.size() - 1))
            {
                Entry& e = table[s];
                if (!e.used)
                {
                    e = Entry{ key, bits, true };
                    ++count;
                    return;
                }
                if (e.key == key)
                {
                    e.teams |= bits;
                    return;
                }
            }
        }
        void grow()
        {
            oc::vector<Entry> old = oc::move(table);
            table.assign(glm::max<size_t>(old.size() * 2, 256), Entry{});
            count = 0;
            for (const Entry& e : old)
                if (e.used)
                    orTeams(e.key, e.teams);
        }
        void clear()
        {
            for (Entry& e : table)
                e = Entry{};
            count = 0;
        }
        void swap(NavCellTeamMap& other) { table.swap(other.table); oc::swap(count, other.count); }
    };
    NavCellTeamMap m_navCellTeams;     // the map the current cycle culls against (built by the previous cycle)
    NavCellTeamMap m_navCellTeamsNext; // being built by the current cycle's slices
    oc::vector<Nav::NavSource> m_navUnitSources[Nav::MaxTeams]; // the current cycle's accepted unit sources
    uint32 m_navFeedCursor = 0; // World root index the next slice starts at (0 = a cycle just published)
    // Lane seeding parameters live on NpcSystem (one set of tweaks); Match reads them for its own
    // route/order seeding.
    float laneSeedSpeed() const { return m_npcs.orderLaneSpeed(); }
    float laneSeedWidth() const { return m_npcs.laneWidth(); }

    MouseListenerHandle m_mouse; // caches window-space mouse pos, wheel + RMB drag accumulation
    glm::vec2 m_mousePos{ 0.0f }; // the sandbox world: always the viewport center (crosshair aim)
    glm::vec2 m_lookDelta{ 0.0f }; // the sandbox world: relative mouse motion since the last windowed frame
    float m_dragDeltaX = 0.0f; // MIDDLE-held horizontal pixels this frame (consumed by the camera)
    float m_wheelAccum = 0.0f;
    bool m_mmbDown = false;
    bool m_rmbDown = false;
    bool m_rmbConsumed = false;  // an RMB action (cancel/connect/route) ate this frame's click, so
                                 // it must NOT also become a move order
    bool m_rmbMoveDrag = false;  // this RMB hold started as a move order: keep steering at the
                                 // cursor until the button comes up
    bool m_placeClicked = false; // LMB edge inside the viewport (consumed by the active mode)
    bool m_rmbClicked = false;   // RMB edge inside the viewport (route waypoint / move order)
    EPlayerMode m_mode = EPlayerMode::Select; // Select IS the neutral mode (player combat removed)
    uint32 m_selectedId = 0;     // Select mode: highlighted structure (stable id; 0 = none)
    // Own-team units selected by box drag; RMB move orders go to them too. Authority only.
    oc::vector<EntityPtr> m_selectedUnits;
    glm::vec2 m_lmbDownPos{ 0.0f };
    bool m_lmbDown = false;
    bool m_lmbReleased = false;  // release edge (consumed by updateWindowed)
    bool m_boxSelectBlocked = false;
    void updateUnitSelection(const Camera& camera);
    bool orderSelectedUnits(const glm::vec3& target, bool freshOrder);
    bool moveOrderAt(const glm::vec3& worldPos, bool includePlayer = true); // RMB move order: the player (unless CTRL) and selected units
    glm::vec3 pointOutsideFootprint(const glm::vec3& clicked, int structure) const; // a click on a building: the reachable point at its face
    bool m_scenarioOrderPending = false;
    uint32 m_scenarioOrderTries = 0;
    bool m_scenarioWaitsForSite = false;
    oc::string m_scenarioSave;
    void issueScenarioOrder();
    void seedRouteLane(uint32 structureId);
    // A walking group's lane stays fresh through the units' own plan requests (Nav's proximity dedup).
    void pruneSelectedUnits();
    bool m_modeKeyWasDown[1] = {};
    // Build UI (see Hotbar.md): PLAY, or the BUILD UI with a free cursor and the page tabs.
    bool m_buildUi = false;
    bool m_crosshairShown = false;
    void armPageItem(int category, int selection);
    void toggleBuildUi();
    void stepSelection(int direction);
    void refreshBuildBar();
    int buildBarPage() const;
    bool m_buildKeyWasDown[4] = {};
    bool m_pageKeyWasDown[6] = {};
    bool m_flyKeyWasDown = false;
    int m_pageSelection[6] = {};
    int m_lastPage = 0;
    // Rotated placement (the Cannon): facing in eighths of a turn, turned by R.
    int m_buildTurn = 0;
    bool m_rotateKeyWasDown = false;
    bool m_upgradeKeyWasDown = false; // U
    glm::vec3 buildFacing() const // the facing direction placeStructure turns the piece to (an entity's forward is -Z)
    {
        const float yaw = (float)m_buildTurn * glm::quarter_pi<float>();
        return glm::vec3(-std::sin(yaw), 0.0f, -std::cos(yaw));
    }
    bool m_saveKeyWasDown = false;
    bool m_loadKeyWasDown = false;
    int m_buildCategory = -1;
    bool isRootPage() const;
    int m_buildSelection = -1;
    bool m_gridKeyWasDown[12] = {};
    bool m_wallPlacing = false;
    glm::vec3 m_wallStart{ 0.0f };
    bool m_rmbUnitsOnly = false;
    bool m_cablePainting = false;
    glm::vec3 m_cablePaintLast{ 0.0f };
    bool m_cablePendingValid = false;
    glm::vec3 m_cablePending{ 0.0f };

    // Teams are SLOTS, never derived from the clientId (ids are never recycled). One Base per playable team.
    uint8 m_numTeams = 2;
    oc::vector<oc::pair<uint32, uint8>> m_lobbyTeams;
    glm::vec3 baseGroundPos(uint8 team) const;
    uint8 allocateClientTeam(uint32 clientId) const;
    int clientTeam(uint32 clientId) const; // -1 = unknown client (no capsule yet); 0 = the server
    // The team a client's request acts as. Callers reject unknown senders first; this clamps.
    uint8 requestTeam(uint32 clientId) const { return (uint8)glm::max(clientTeam(clientId), 0); }
    glm::vec3 teamStartPos(uint8 team) const; // spawn/respawn anchor beside that team's Base

    // ---- CO-OP ----
    // The wave team. Co-op runs two Force teams, so every team index stays below 2.
    static constexpr uint8 CoopAiTeam = 1;
    // PvP arena rock grid (generatePvpGrid). The server broadcasts it as "GMp" before the structure replay.
    struct CoopMap
    {
        oc::vector<uint8> blocked;  // one per cell, row-major z * cellsX + x (1 = rock)
        oc::vector<uint16> depth;   // BFS steps from the seed cells over open cells (0xFFFF unreachable)
        oc::vector<int> reachable;  // open + reachable cell indices
        int cellsX = 0, cellsZ = 0; // grid size
        float cellSize = 5.0f;      // one rock block
        glm::vec2 origin{ 0.0f };   // world (x, z) of cell (0, 0)'s min corner
        uint16 maxDepth = 1;
        bool pvp = false;           // the grid is built (a PvP arena)
        EPvpMap pvpMap = EPvpMap::Lane;
        bool built = false;
    };
    // No-op when already built for that arena.
    void rebuildPvpMap(EPvpMap map);
    void generatePvpGrid();              // the PvP arena layouts (+ rock border): blocked cells, flood fill, rects
    void finishGrid(oc::span<const int> seedCells); // BFS from the seeds, seal pockets, merged rects
    void spawnTerrain();                 // rocks under m_terrainRoot, then the arena's nodes
    void spawnPvpNodes();                // the arena's node table (skips cells that landed in rock)
    void sendMapSeed();                  // server: the GMp broadcast (the PvP arena)
    glm::vec3 coopCellCenter(int index) const;
    int coopCellAt(const glm::vec3& pos) const; // -1 outside the map square
    // A move destination inside a rock is unreachable (the A* and every unit plan to it fail):
    // clamp it to the nearest open cell center. Identity when the map is absent or the cell open.
    glm::vec3 clampToOpenGround(const glm::vec3& pos) const;
    CoopMap m_coopMap;
    EntityPtr m_terrainRoot; // the arena's rocks live under it; removed on regeneration
    oc::vector<glm::vec4> m_terrainRects; // merged blocked runs (minX, minZ, maxX, maxZ)
    EPvpMap m_pvpMap = EPvpMap::Lane; // PvP arena (setPvpMap; clients follow GMp)
    glm::vec2 m_pvpInterior{ 65.0f, 20.0f }; // the arena's open half-extents (placement bounds)
    void tickWaves(float deltaSec);  // authority: the wave clock
    void setCoopWeather(bool night, bool matchEnd = false); // authority, at dusk and dawn: the night's air into the Weather rows
    void tickCoopWeather(float deltaSec); // authority: the weather's spells, eased into the Weather rows
    void queueWave();                // pick a compass direction, size the swarm, seed its lane
    void tickCoopSpawns();           // trickle: the wave's spawns on a per-frame budget
    // Raiders (authority, ~1 s): idle demons march on their nearest building. See CoopWaves.md.
    void tickRaiders(float deltaSec);
    float m_raiderTimer = 0.0f;
    oc::vector<glm::vec3> m_raiderTargets; // scratch: the attackable buildings' ground points
    // Wave composition, rolled once per wave in queueWave (see CoopWaves.md). Authority only.
    struct WaveMixEntry { ENpcType type; float weight; };
    ENpcType sampleMix(const oc::fixed_vector<WaveMixEntry, 14>& mix) const;
    mutable uint64 m_mixRng = 0; // SplitMix64 state (glm::linearRand never reaches its max)
    oc::fixed_vector<WaveMixEntry, 14> m_waveMix;
    int m_lastArchetype = -1;
    bool m_coop = false;
    float m_matchTime = 0.0f;    // authority sim seconds since the world spawned: the HUD "Time" clock, saved/restored
    float m_waveTimer = 0.0f;    // seconds to the next wave of the night (0 at dusk)
    int m_waveIndex = 0;         // waves launched so far
    // Waves come at night only (see CoopLight.md and CoopWaves.md).
    bool m_night = false;
    int m_weatherNight = -1;
    float m_weatherSpell = 0.0f;
    float m_weatherTarget = 0.0f;
    float m_weatherStep = 0.0f;
    bool m_timeOfDayEdited = false; // the Time of day tweak was edited by hand: no night is counted for it
    int m_nightIndex = 0;        // nights started so far, saved
    int m_nightWave = 0;         // waves launched this night (the night's build-up)
    float m_waveScale = 1.0f;    // x the NEXT wave's budget, rolled ahead (tickWaves: the night's build-up and variation)
    int waveLevel() const;       // what sizes a wave, 0-based: the night (by day the coming one)
    void stampLightRules();      // authority, per frame: the runtime unit / structure params the light rules own
    float daylight() const;      // 0 = night .. 1 = full day (a smooth step over the sun's height); 1 outside the sandbox world
    // The Beacon's beam and cloud hole (sandbox, every instance). See CoopLight.md.
    void tickBeacon(float deltaSec);
    void restoreBeacon();        // the cloud tweaks back to their values before the beacon took them
    // Spawn fog at a wave's spawn site (clients get it through GWv). See CoopEvents.md.
    struct SpawnFog { glm::vec3 pos{ 0.0f }; float radius = 0.0f; float age = -1.0f; }; // age < 0 = a free slot
    static constexpr int c_spawnFogSites = 4;
    SpawnFog m_spawnFog[c_spawnFogSites];
    int m_spawnFogNext = 0;
    void addSpawnFog(const glm::vec3& pos, float radius);
    void tickFogEffects(float deltaSec);
    // Faction layer (see CoopEvents.md): whose land each cell is.
    FactionLayer m_faction;
    oc::vector<FactionLayer::Source> m_factionSources;
    // After a load the land is set to its end state once the field zones refresh. < 0: none pending.
    float m_factionSettleIn = -1.0f;
    void tickFaction(float deltaSec);
    // Enemy outposts: the ring of dark beams around the Base (see CoopEvents.md). ground: height from the collider.
    struct EnemyOutpost { glm::vec3 pos{ 0.0f }; bool ground = false; };
    oc::vector<EnemyOutpost> m_outposts;
    glm::vec3 m_outpostBase{ 0.0f };
    float m_outpostGroundTimer = 0.0f;
    void tickOutposts(float deltaSec, const glm::vec3* basePos);
    // Lightning flashes (look only). age < 0 = a free slot.
    struct Lightning { glm::vec3 pos{}, ground{}; float age = -1.0f, life = 0.0f; bool strike = false, fork = false; uint32 seed = 0; };
    Lightning m_lightning[2];
    float m_lightningTimer = 0.0f;
    void tickLightning(float deltaSec);
    bool m_beaconSet = false;
    float m_beaconPower = 0.0f;
    float m_beaconNightSec = 0.0f;
    bool m_beaconLit = false;
    float m_beaconGlow = 0.0f;
    float m_beaconClimb = 0.0f;
    float m_beaconIgnite = 0.0f;
    struct BeaconSaved { bool vortexEnabled; float centreXKm, centreZKm, strength, spin, coverageVariation, macroVariation, eyeScale, lightIntensity; glm::vec3 lightColor; } m_beaconSaved{};
    float m_wavePendingBudget = 0.0f; // POINTS of the current wave still to spawn (trickled)
    glm::vec3 m_waveOrigin{ 0.0f };
    // Blob radius, sized once per wave in queueWave from the expected body count. Rides the save.
    float m_waveRadius = 8.0f;
    float waveSpawnRadius(float budget) const;
    // Recent wave spawn points: a new roll rejects a spot where a body was just parked.
    static constexpr int c_waveRecentSpawns = 32;
    glm::vec2 m_waveRecent[c_waveRecentSpawns]{};
    int m_waveRecentCount = 0, m_waveRecentNext = 0;
    glm::vec3 m_waveDest{ 0.0f };
    // Waves are sized in budget points (Game/Coop settings), each type at its own cost.
    float nextWaveBudget() const;
    float nightWaveInterval() const;
    float waveCostOf(ENpcType t) const { return glm::max(m_settings.waveCost[(int)t], 0.1f); }
    // Live units of every team (O(1), from the component's counts).
    int aiAliveCount() const;

    // ---- THE SANDBOX WORLD (see sandboxWorld()) ----
    bool m_sandboxWorld = false;
    glm::vec3 m_worldAnchor{ 0.0f, 20.0f, 0.0f };    // setWorldAnchor: the player's start
    glm::vec3 m_worldAnchorDir{ 0.0f, 0.0f, -1.0f }; // ... and the start view direction
    // The authority places the Base once the terrain collider has streamed in under the anchor.
    bool m_siteFound = false;
    float m_siteGroundTimer = 0.0f;
    float m_siteWaitTimer = 0.0f;
    void tickBaseSite(float deltaSec);
    void spawnLocalPlayer(); // the authority's own capsule at m_playerStart (+ the server-primary flag)
    // The ground for something that stands there: collider height, else the coarse terrain height, else the fallback.
    float groundY(float x, float z, float fallback) const { return m_structures.groundHeightAt(x, z, fallback, true); }
    // The "can't build here" HUD line.
    void showBuildReason(const char* reason);

    bool m_enabled = false;
    uint32 m_team = 0;       // our team: 0 on the server; a client takes the team the server gave its capsule
    bool m_isServer = false;
    bool m_isClient = false;
    float m_statTimer = 0.0f;
    int m_cableSyncCursor = 0;
    uint32 m_cableFillCursor = 0;
    oc::unordered_map<uint32, EntityPtr> m_clientPlayers; // server: clientId -> capsule (the only per-client store)
    float m_damageTimer = 0.0f;

    // Corridor anchors: one Base at each end; clients spawn beside theirs.
    glm::vec3 m_basePos{ -55.0f, 0.0f, 0.0f };
    glm::vec3 m_playerStart{ -55.0f, 1.0f, -6.0f };
    glm::vec3 m_enemyBasePos{ 55.0f, 0.0f, 0.0f };
};

// ---- Shared by the Match*.cpp implementation units (module linkage, NOT exported) ----
// GameMatch's bodies are split over the Match*.cpp files (see CONTEXT.md). Everything more than one of them reads is declared here.
inline constexpr float c_corridorHalfLength = 65.0f; // Lane/Wide/Chokepoints x extent of the play area
inline constexpr float c_corridorHalfWidth = 20.0f;  // Lane z extent
inline constexpr float c_waveRadiusMax = 300.0f; // the largest wave blob (waveSpawnRadius)
// The 12 hotbar slots' key captions: QWER / ASDF / ZXCV, row-major (see MatchInput.cpp).
inline constexpr oc::string_view c_gridKeyLabels[12] = { "Q", "W", "E", "R", "A", "S", "D", "F", "Z", "X", "C", "V" };
inline constexpr oc::string_view c_gridNumberKeyLabels[12] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "-", "=" };
// Sandbox build bar: the open page's items on the number row, and the page tabs in the HUD strip (GameHud::setTabs).
inline constexpr int c_buildBarTabs = 6;
inline constexpr oc::string_view c_buildBarKeyLabels[12] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "-", "=" };
// 3-5 char shorthands, indexed by EStructureType (the same vocabulary as the hotbar slot and the world tag).
inline constexpr const char* c_structureShortNames[] = { "LNTN", "HRTH", "LMBR", "CRYS",
    "WOOD", "MIRR", "STNW", "GLNT", "BRK", "WALL", "TOWR", "STOR",
    "BUIL", "BEACN", "LIGHT", "TR-W", "ROAD", "CRS-L", "CRS-W", "CRS-R", "HOUS", "HEAL", "QRRY", "BRDG", "GATE", "LENS", "SRCH", "WALK", "ARMR", "MAGE", "RAIL", "CANN", "AMMO", "AMST",
    "WRES", "WABS", "WRET", "WTCH", "BLST", "FARM", "FIELD", "MINE", "TMBR" };
static_assert(oc::size(c_structureShortNames) == (size_t)EStructureType::Count);
// Barracks popup captions, in ENpcType order.
inline constexpr const char* c_unitTypeNames[] = { "Grunt", "Brute", "Runner", "Spitter", "Swarm",
    "Elite", "Giant", "Titan", "Lobber", "Spawner", "Warrior", "Bulwark", "Aegis" };
static_assert(oc::size(c_unitTypeNames) == (size_t)ENpcType::Count);
static_assert((int)ENpcType::Count == GameUnitTypeCount); // GameMatchSettings::waveCost
// Barracks popup buttons, in order: the producible types.
inline constexpr uint8 c_barracksMenu[] = { (uint8)ENpcType::Grunt, (uint8)ENpcType::Warrior,
    (uint8)ENpcType::Brute, (uint8)ENpcType::Runner, (uint8)ENpcType::Swarm };
// Build ghost: the structure's box as a wireframe at the snapped position.
void drawStructureGhost(EStructureType type, const glm::vec3& groundPos, uint32 color);
