module Game;

import Core;
import Core.glm;
import Core.SDL;
import Core.Log;
import Settings;
import Core.Camera;
import Core.Rect;
import Core.Transform;
import Core.GameHud;
import Input;
import UI;
import Entity;
import Physics;
import Force;
import RendererVK;
import Network;
import Nav;
import Particle; // the reveal smoke's puff stream
import Spatial;
import Threading; // the nav feed rides the post-update batch
import :Match;
import :GameCamera;
import :Player;
import :Structures;
import :Npc;
import :Sound;

// Match core: construction, world spawn, the frame entry points, the nav feed, player ticks and the HUD.

GameMatch::GameMatch(bool enabled, bool coop) : m_coop(coop), m_enabled(enabled)
{
    if (!m_enabled)
        return;
    m_sandboxWorld = coop;
    GameSound::discardPosted();
    // Only the co-op AI seeds lanes toward hunted targets. PvP has no AI team.
    Globals::settings.game.unitParams.huntSeedTeam = coop ? (int)CoopAiTeam : -1;
    Globals::settings.game.unitParams.localTeam = m_team;
    // Sandbox: no y = 0 plane for the unit height rules.
    Globals::settings.game.unitParams.flatGround = !m_sandboxWorld;
    stampLightRules();
    m_structures.setTerrainGround(m_sandboxWorld);
    m_structures.setBaseLand(m_sandboxWorld); // the players place the Base, and build only on its land
    m_player.setDirectControl(m_sandboxWorld);
    if (m_sandboxWorld)
        m_player.setKillFloor(-1000.0f);
    Globals::gameHud.setCrosshair(m_sandboxWorld);
    // A time of day set by hand is no day that passed. The sun cycle writes the value without a listener.
    Tweak::onChange(Globals::settings.sky.timeOfDay, this, [this] { m_timeOfDayEdited = true; });
    Globals::settings.game.unitParams.revealPuff = m_sandboxWorld ? Globals::particleSystem.createPuffStream("Effects/reveal_smoke.pfx") : UINT32_MAX;
    Globals::settings.game.unitParams.deathPuff = Globals::particleSystem.createPuffStream("Effects/demon_death.pfx");
    GameProjectileComponent::params.impactPuff = Globals::particleSystem.createPuffStream("Effects/shell_blast.pfx");
    GameProjectileComponent::params.impactFlash = Globals::particleSystem.createPuffStream("Effects/shell_flash.pfx");
    GameProjectileComponent::params.fireImpactPuff = Globals::particleSystem.createPuffStream("Effects/fire_blast.pfx");
    GameProjectileComponent::params.fireImpactFlash = Globals::particleSystem.createPuffStream("Effects/fire_flash.pfx");
    GameProjectileComponent::params.muzzlePuff = Globals::particleSystem.createPuffStream("Effects/muzzle_flash.pfx");
    GameProjectileComponent::params.muzzleSmoke = Globals::particleSystem.createPuffStream("Effects/muzzle_smoke.pfx");

    // Top-down shadow preset (the sandbox world keeps its own shadows and clouds).
    m_sandboxShadowParams = Globals::rendererVK.shadowParams();
    if (!m_sandboxWorld)
    {
        ShadowParams preset = m_sandboxShadowParams;
        preset.maxDistance = 250.0f;
        preset.splitLambda = 0.5f;
        preset.casterPad = 500.0f;
        preset.depthBias = 0.0f;
        preset.normalBias = 0.0f;
        Globals::rendererVK.setShadowParams(preset);
        Globals::rendererVK.setCloudsSuppressed(true);
    }
    else
    {
        // Light-rule palette: warm gold for the players, violet for the demons. Restored in ~GameMatch.
        glm::vec3* colors = Globals::settings.force.teamColors;
        m_savedTeamColors[0] = colors[0];
        m_savedTeamColors[1] = colors[CoopAiTeam];
        colors[0] = glm::vec3(1.0f, 0.72f, 0.28f);
        colors[CoopAiTeam] = glm::vec3(0.62f, 0.22f, 1.0f);
        Tweak::notifyChanged(colors[0]);
        Tweak::notifyChanged(colors[CoopAiTeam]);
    }

    Globals::navSystem.initialize();
    // Set the team cap explicitly: a co-op session can chain into a PvP one in the same process.
    Globals::forceSystem.setNumTeams(m_coop ? 2 : 8);

    // The structure roster deregisters through this one notification. Cleared in ~GameMatch.
    Globals::world.setOnRootEntityRemoved([this](const Entity* entity)
    {
        m_structures.onWorldRootRemoved(entity);
    });
    // Route change: live units keep their march index, clamped to the new route.
    m_structures.onRouteLiveUnits = [](uint32 sourceId, oc::span<const glm::vec3> route)
    {
        for (const EntityPtr& e : Globals::world.rootEntities())
            if (GameUnitComponent* u = getComponent<GameUnitComponent>(e.get()); u && u->sourceId == sourceId)
            {
                u->routeCount = (uint8)glm::min((int)route.size(), (int)GameUnitComponent::MaxRoutePoints);
                for (int i = 0; i < u->routeCount; ++i)
                    u->route[i] = route[i];
                u->routeIndex = (uint8)glm::min((int)u->routeIndex, glm::max((int)u->routeCount - 1, 0));
            }
    };

    m_mouse = Globals::input.addMouseListener();
    // Middle drag yaws the camera; RMB steers the player.
    m_mouse->onMouseMoved = [this](const SDL_MouseMotionEvent& evt)
    {
        if (m_sandboxWorld)
        {
            if (m_buildUi && !m_mmbDown)
            {
                m_mousePos = glm::vec2(float(evt.x), float(evt.y));
                return;
            }
            // Relative mouse: only the motion counts. The aim is the crosshair.
            if (Globals::input.isWindowHasFocus() && Globals::ui.isViewportFocused() && !Globals::ui.isEscapeMenuOpen()
                && !Globals::ui.isMainMenuActive())
                m_lookDelta += glm::vec2(evt.xrel, evt.yrel);
            return;
        }
        const glm::vec2 pos(float(evt.x), float(evt.y));
        if (m_mmbDown)
            m_dragDeltaX += pos.x - m_mousePos.x;
        m_mousePos = pos;
    };
    m_mouse->onMousePressed = [this](const SDL_MouseButtonEvent& evt)
    {
        const bool inViewport = Globals::input.isWindowHasFocus() && Globals::ui.isViewportFocused()
            && !Globals::input.isMouseCaptured();
        if (evt.button == 2)
            m_mmbDown = true;
        if (evt.button == 3)
        {
            m_rmbDown = true;
            if (inViewport)
                m_rmbClicked = true;
        }
        if (evt.button == 1 && inViewport)
        {
            m_placeClicked = true;
            m_lmbDown = true;
            m_lmbDownPos = m_sandboxWorld ? m_mousePos : glm::vec2(float(evt.x), float(evt.y));
        }
    };
    m_mouse->onMouseReleased = [this](const SDL_MouseButtonEvent& evt)
    {
        if (evt.button == 2)
            m_mmbDown = false;
        if (evt.button == 3)
            m_rmbDown = false;
        if (evt.button == 1 && m_lmbDown)
        {
            m_lmbDown = false;
            m_lmbReleased = true;
        }
    };
    m_mouse->onMouseWheelMoved = [this](const SDL_MouseWheelEvent& evt)
    {
        m_wheelAccum += float(evt.y);
    };
}

GameMatch::~GameMatch()
{
    if (!m_enabled)
        return;
    Globals::jobSystem.wait(m_labelsCounter); // the labels job reads this object
    m_ship.despawn(); // its entity off the root list, its body out of the world
    if (m_rallyMarker)
        Globals::world.removeRootEntity(m_rallyMarker.get());
    m_rallyMarker = EntityPtr();
    Globals::gameHud.removeCounter("Hint|Ship");
    Globals::gameHud.removeCounter("Hint|Flag");
    Globals::gameHud.setTabs({}, -1); // the build bar's tab strip
    Globals::rendererVK.clearSceneFocus();
    // The debug mode stays as it is: it is a baked shader define, and only its tweak callback reloads the pipeline.
    if (!m_sandboxWorld)
    {
        ShadowParams restored = m_sandboxShadowParams;
        restored.debugMode = Globals::rendererVK.shadowParams().debugMode;
        Globals::rendererVK.setShadowParams(restored);
        Globals::rendererVK.setCloudsSuppressed(false);
    }
    else
    {
        glm::vec3* colors = Globals::settings.force.teamColors;
        colors[0] = m_savedTeamColors[0];
        colors[CoopAiTeam] = m_savedTeamColors[1];
        Tweak::notifyChanged(colors[0]);
        Tweak::notifyChanged(colors[CoopAiTeam]);
    }
    restoreBeacon();
    if (m_coop)
        setCoopWeather(false, /*matchEnd*/ true);
    Globals::settings.game.unitParams.fieldPush = true;
    Globals::settings.game.unitParams.sunBurnTeam = -1;
    Globals::settings.game.unitParams.shadowTeam = -1;
    Globals::settings.game.unitParams.lightPointCount = 0;
    Globals::settings.game.unitParams.lightConeCount = 0;
    Globals::settings.game.unitParams.revealPuff = UINT32_MAX;
    Globals::settings.game.unitParams.deathPuff = UINT32_MAX;
    Globals::settings.game.unitParams.slowTeam = -1;
    Globals::settings.game.unitParams.fieldZoneCount = 0;
    if (m_sandboxWorld)
        Globals::settings.forceSystem.bakeSampleHeight = m_savedBakeHeight;
    Globals::settings.game.unitParams.sunDps = 0.0f;
    Globals::settings.game.unitParams.sunShare = 0.0f;
    Globals::settings.game.structures.solarDaylight = 1.0f;
    Globals::settings.game.structures.fieldNight = 1.0f;
    Globals::gameHud.setCrosshair(false);
    Globals::gameHud.removeCounter("World|Sun");
    Globals::gameHud.removeCounter("Hint|Can't build");
    Tweak::removeListeners(this);
    applyPause(false); // a shared pause must not outlive the match (exit-to-menu mid-pause)
    Globals::navSystem.clear(); // waits on in-flight builds before the world goes
    // Holders drop their EntityPtrs first, so the World's batch release is the last reference to everything.
    m_structures.clear();
    m_player.despawn();
    m_clientPlayers.clear();
    m_selectedUnits.clear();
    m_terrainRoot = {};
    m_ground = {};
    m_outposts.clear();
    Globals::world.setOnRootEntityRemoved(nullptr); // before the wipe: the callback captures this object
    m_npcs.clear();
}

void GameMatch::spawnWorld()
{
    if (!m_enabled)
        return;
    m_isServer = Globals::networkManager.role() == ENetRole::Server;
    m_isClient = Globals::networkManager.role() == ENetRole::Client;
    m_weatherNight = -1;
    if (m_coop)
    {
        // Co-op: the players place their own Base. Waves come at night, once it is built.
        m_basePos = m_worldAnchor;
        m_playerStart = m_worldAnchor;
        m_waveTimer = 0.0f;
        if (!m_isClient && m_settings.startTimeOfDay >= 0.0f)
        {
            Globals::settings.sky.sunCycle = true;
            Globals::settings.sky.timeOfDay = glm::min(m_settings.startTimeOfDay, 23.99f);
        }
    }

    if (!m_sandboxWorld)
        m_ground = Globals::world.spawnAssetFile("Entities/Game/ground.pre",
            Transform(glm::vec3(0.0f, -0.5f, 0.0f)), true); // box top = walkable y 0
    if (m_ground)
    {
        m_ground->setName("Ground");
        Globals::world.addRootEntity(m_ground);
    }

    // NOTE: no setOnGameEvent here - main.cpp owns the single dispatcher (lobby + game routing)
    if (m_isServer)
    {
        // Structure changes broadcast to the client mirrors; only Gq* requests may come FROM clients.
        m_structures.onStructurePlaced = [this](int index) { sendStructurePlaced(index); };
        m_structures.onStructureRemoved = [this](uint32 id)
        {
            uint8 buffer[8];
            NetWriter writer(buffer);
            writer.write<uint32>(id);
            Globals::networkManager.fireNetworkEvent("GRm", writer.data());
        };
        // Cables sit outside the GSt stats, so a finished blueprint re-fires GPl.
        m_structures.onStructureBuilt = [this](uint32 id)
        {
            if (const int index = m_structures.structureIndexById(id); index >= 0)
                sendStructurePlaced(index);
        };
        m_structures.onRouteChanged = [this](uint32 id)
        {
            seedRouteLane(id);
            if (const int index = m_structures.structureIndexById(id); index >= 0)
                sendRoute(index);
        };
        m_structures.onAreaOp = [this](const StructureSystem::AreaOp& op) { sendAreaOp(op); };
        m_structures.onAreasCleared = [] { Globals::networkManager.fireNetworkEvent("GAc"); };
        m_structures.onAreaState = [](int cx, int cz, bool bare)
        {
            uint8 buffer[12];
            NetWriter writer(buffer);
            writer.write<int32>(cx);
            writer.write<int32>(cz);
            writer.write<uint8>(bare ? 1u : 0u);
            Globals::networkManager.fireNetworkEvent("GAh", writer.data());
        };
        m_structures.onUnitTypeChanged = [this](uint32 id)
        {
            if (const int index = m_structures.structureIndexById(id); index >= 0)
                sendUnitType(index);
        };
        // (+ the text chat "ChM" - a string up to 256B; ChatSystem::c_maxEventBytes, Game:Chat)
        Globals::networkManager.setEventFilter([](uint32, oc::string_view name, oc::span<const uint8> data, Entity*)
        {
            return (name.size() >= 2 && name[0] == 'G' && name[1] == 'q' && data.size() <= 64)
                || (name == "GqA" && data.size() <= 160)
                || (name == "ChM" && data.size() <= 256);
        });
    }

    if (!m_isServer && !m_isClient) // single player: the server binding above did not run
        m_structures.onRouteChanged = [this](uint32 id) { seedRouteLane(id); };
    // Co-op: the terrain is the map (no rock grid or resource nodes).
    if (!m_coop)
    {
        // PvP arena: the authority builds now; a client builds the same layout when GMp arrives.
        if (!m_isClient)
            rebuildPvpMap(m_pvpMap);
        else
            m_structures.setPlacementBounds(
                glm::vec2(-c_corridorHalfLength, -c_corridorHalfWidth),
                glm::vec2(c_corridorHalfLength, c_corridorHalfWidth));
    }
    if (!m_isClient)
    {
        if (!m_coop)
        {
            // One Base per playable team. The server's capsule sits beside its own team's Base.
            for (uint8 t = 0; t < m_numTeams; ++t)
                m_structures.spawnBase(baseGroundPos(t), t);
            m_team = allocateClientTeam(0);
            Globals::settings.game.unitParams.localTeam = m_team;
            m_player.setTeam(m_team);
            m_playerStart = teamStartPos((uint8)m_team);
        }
        // Respawn on a free cell near the anchor, so that buildings do not swallow the capsule.
        m_player.setRespawnResolver([this](const glm::vec3& anchor)
        {
            constexpr float c_step = StructureSystem::GridCellSize;
            for (int ring = 0; ring <= 8; ++ring)
            {
                const int probes = ring == 0 ? 1 : 8 * ring;
                for (int k = 0; k < probes; ++k)
                {
                    const float a = (float)k / (float)probes * glm::two_pi<float>();
                    const glm::vec3 p = StructureSystem::snapToGrid(EStructureType::Emitter,
                        anchor + glm::vec3(std::cos(a), 0.0f, std::sin(a)) * (c_step * (float)ring));
                    if (m_structures.cellsFree(EStructureType::Emitter, p,
                        glm::quat(1.0f, 0.0f, 0.0f, 0.0f), /*ignoreCables*/ true))
                        return glm::vec3(p.x, m_sandboxWorld ? groundY(p.x, p.z, anchor.y - 1.5f) + 1.5f : anchor.y, p.z);
                }
            }
            return anchor;
        });
        if (m_sandboxWorld)
            m_player.setRespawnPos(m_worldAnchor); // the camera waits here while the terrain streams in
        else
            spawnLocalPlayer();
    }
    else if (m_sandboxWorld)
        m_player.setRespawnPos(m_worldAnchor); // until the adopted capsule exists

    // Spawn view faces the map centre (the sandbox world keeps its start direction).
    const glm::vec3 cameraAnchor = m_isClient && !m_coop
        ? m_enemyBasePos + glm::vec3(0.0f, 1.0f, -6.0f) : m_playerStart;
    if (m_sandboxWorld)
        m_camera.setLookDir(m_worldAnchorDir); // the sandbox camera's start view
    else
        m_camera.setYawToward(glm::vec3(0.0f) - cameraAnchor);

    if (m_sandboxWorld)
        Globals::gameHud.setHotbarLayout(0, c_buildBarKeyLabels); // one row: the build bar
    else
        Globals::gameHud.setHotbarLayout(4, c_gridKeyLabels);
    Globals::gameHud.setHotbarVisible(true);
    m_buildCategory = -1;
    refreshBuildHotbar();

    if (m_sandboxWorld)
        Log::info("Game mode (sandbox world): WASD walk, Space jumps, LShift sprints, the mouse looks, LMB at the "
                  "crosshair places / inspects. BUILD: Z X C V B N open a page (Emplacement, Unit, Structure, "
                  "Production, Resource, Areas), Tab steps through them, Q / E pick the item, LMB places, RMB or Esc cancels, G deletes. The number "
                  "row arms a slot directly. Buildings need flat, dry ground without trees or rocks");
    else
        Log::info("Game mode: SELECT by default (click inspects, RMB moves the "
                  "player). Grid hotkeys QWER/ASDF/ZXCV or click the slots: Q/W/E/R/A = the build pages, "
                  "X = delete, C = cancel. Roads are physical: paint (press + drag) a run between buildings");
    if (m_coop && m_settings.coopEnemies)
        Log::info("CO-OP: place the Beacon (Tab, the Resource page) and defend it - the demons come at night once it stands");
    else if (m_coop)
        Log::info("CO-OP: no enemies (\"Game/Coop/Spawn enemies\" is off) - build in peace");
}

void GameMatch::spawnLocalPlayer()
{
    m_player.spawn(m_playerStart); // clients adopt the capsule the server spawns for them
    // The server's own capsule is primary: never handed off by proximity transfer.
    if (m_isServer && m_player.entity())
        Globals::networkManager.setServerPrimary(*m_player.entity(), true);
}

// ---- the sandbox world's Base site ----

void GameMatch::tickBaseSite(float deltaSec)
{
    // Wait for the terrain under the anchor, then a moment more for the tree and rock colliders.
    constexpr float c_settleSec = 2.0f;
    constexpr float c_giveUpSec = 60.0f; // no ground at all: the Base goes at the anchor
    m_siteWaitTimer += deltaSec;
    const float anchorGround = groundY(m_worldAnchor.x, m_worldAnchor.z, -FLT_MAX);
    if (anchorGround == -FLT_MAX && m_siteWaitTimer < c_giveUpSec)
        return;
    m_siteGroundTimer += deltaSec;
    if (anchorGround != -FLT_MAX && m_siteGroundTimer < c_settleSec)
        return;

    // The player starts on the anchor. No Base yet: the players place it, and then the land around it is theirs.
    const float startY = anchorGround == -FLT_MAX ? m_worldAnchor.y : anchorGround;
    m_playerStart = glm::vec3(m_worldAnchor.x, startY + 1.5f, m_worldAnchor.z);
    glm::vec2 ahead(m_worldAnchorDir.x, m_worldAnchorDir.z);
    ahead = glm::dot(ahead, ahead) > 1e-6f ? glm::normalize(ahead) : glm::vec2(0.0f, -1.0f);
    if (Globals::settings.game.ship.enabled)
    {
        // The game starts in the air on the ship, 50 m over the start, with the player at the helm.
        constexpr float c_startHeight = 50.0f;
        const float yaw = std::atan2(-ahead.x, -ahead.y);
        const glm::quat shipRot = glm::angleAxis(yaw, glm::vec3(0.0f, 1.0f, 0.0f));
        const ShipLayout& layout = GameShip::layoutOf((EShipType)Globals::settings.game.ship.type);
        const glm::vec3 centre = glm::vec3(m_worldAnchor.x, startY + c_startHeight, m_worldAnchor.z)
            - shipRot * glm::vec3(layout.centreX(), 0.0f, 0.0f);
        m_siteFound = true;
        spawnShip((EShipType)Globals::settings.game.ship.type, centre, yaw); // it hovers there until the pilot moves it
        m_structures.setShipPose(true, m_ship.position(), m_ship.rotation(), false);
        m_structures.tickShipStructures();
        m_structures.ensureShipRails();
        m_basePos = glm::vec3(m_worldAnchor.x, startY, m_worldAnchor.z);
        m_player.setRespawnPos(m_playerStart);
        m_playerStart = m_ship.toWorld(m_ship.layout().helmLocal() + glm::vec3(0.0f, 1.5f, 0.0f));
        spawnLocalPlayer();
        m_piloting = true;
        Log::info(oc::format("Sandbox world: the ship flies over the start at ({:.0f}, {:.1f}, {:.0f})", centre.x, centre.y, centre.z));
        if (m_scenarioWaitsForSite)
        {
            m_scenarioWaitsForSite = false;
            runScenario(m_scenarioSave);
        }
        return;
    }
    m_siteFound = true; // no ship: the player starts on foot
    m_basePos = glm::vec3(m_worldAnchor.x, startY, m_worldAnchor.z);
    m_player.setRespawnPos(m_playerStart);
    spawnLocalPlayer();
    Log::info(oc::format("Sandbox world: the player starts at ({:.0f}, {:.1f}, {:.0f})", m_playerStart.x, m_playerStart.y, m_playerStart.z));
    if (m_scenarioWaitsForSite) // a --scenario that came before the site: the load moves the player
    {
        m_scenarioWaitsForSite = false;
        runScenario(m_scenarioSave);
    }
}

// Called by main where the tree records are readable (see setHarvestSource).
void GameMatch::surveyHarvest()
{
    SurveyProbe& probe = m_survey;
    if (!probe.wanted)
    {
        probe.known = false;
        return;
    }
    probe.wanted = false;
    if (!probe.known)
        probe.known = m_structures.surveyRecords(probe.centre, probe.radius, probe.records);
}

const oc::vector<StructureSystem::SurveyRecord>* GameMatch::askSurvey(const glm::vec2& centre, float radius)
{
    SurveyProbe& probe = m_survey;
    if (!m_structures.hasHarvestSource())
    {
        probe.records.clear();
        return &probe.records;
    }
    if (probe.centre != centre || probe.radius != radius)
    {
        probe.centre = centre;
        probe.radius = radius;
        probe.known = false;
    }
    probe.wanted = true;
    return probe.known ? &probe.records : nullptr;
}

// ---- the frame ----

// Pre-physics: only the player body writes here (see Match.ixx).
void GameMatch::updatePlayer(float deltaSec)
{
    if (!m_enabled)
        return;
    ProfileScope scope("Game player", EProfileCategory::Game);
    if (m_isClient)
    {
        // Client: adopt and drive our own capsule; the world sim is remote.
        m_player.clientAdopt(teamStartPos((uint8)m_team));
    }
    tickShip(deltaSec); // the ship moves first: the player's walk is relative to its deck
    tickLadderLift(deltaSec);
    m_player.tickMovement(m_camera.forwardPlanar(), deltaSec);
    // Sandbox staff light regenerates by daylight and from a nearby light store, which the authority pays from.
    if (m_sandboxWorld && m_player.entity())
    {
        float scale = daylight();
        if (scale < 1.0f)
        {
            const glm::vec3 pos = m_player.bodyPos();
            const float reach = m_structures.lightHubReach();
            const float rate = Globals::settings.game.player.energyRegenRate * deltaSec;
            const float room = glm::max(m_player.energyMax() - m_player.energy(), 0.0f);
            for (const StructureSystem::Ref& s : m_structures.structures())
            {
                if ((s.type != EStructureType::Battery && s.type != EStructureType::Base) || s.state->blueprint
                    || s.state->team != (uint32)m_team || s.state->store[0] <= 0.01f)
                    continue;
                if (glm::distance(glm::vec2(pos.x, pos.z), glm::vec2(s.entity->pos.x, s.entity->pos.z)) > reach)
                    continue;
                const float want = glm::min(rate * (1.0f - scale), room);
                const float paid = m_isClient ? want : glm::min(want, s.state->store[0]);
                if (!m_isClient)
                    s.state->store[0] -= paid;
                scale += rate > 0.0f ? paid / rate : 0.0f;
                break;
            }
        }
        m_player.setRegenScale(scale);
    }
    else
        m_player.setRegenScale(1.0f);
    m_player.tickShieldAndHealth(deltaSec); // body writes too: the shield push impulse, the death stop
}

// Post-join (see Match.ixx for the placement + its consequences).
void GameMatch::update(float deltaSec)
{
    if (!m_enabled)
        return;
    ProfileScope scope("Game update", EProfileCategory::Game);
    if (m_scenarioOrderPending && !m_isClient)
        issueScenarioOrder();

    // SIM LOD focus: every player, plus friendly unit clusters (refreshed every 0.25 s; see Game CONTEXT.md).
    {
        ProfileScope focusScope("Sim LOD focus", EProfileCategory::Game);
        glm::vec3 focus[World::MaxSimLodFocus];
        uint32 focusCount = 0;
        focus[focusCount++] = m_player.bodyPos();
        for (const auto& [id, p] : m_clientPlayers)
            if (p && focusCount < World::MaxSimLodFocus)
                focus[focusCount++] = p->pos;
        m_focusClusterTimer -= deltaSec;
        if (m_focusClusterTimer <= 0.0f)
        {
            m_focusClusterTimer = 0.25f;
            m_focusClusters.clear();
            const float r2 = m_settings.focusClusterRadius * m_settings.focusClusterRadius;
            const auto nearPoint = [&](const glm::vec3& a, const glm::vec3& b) {
                const glm::vec2 d(a.x - b.x, a.z - b.z);
                return glm::dot(d, d) < r2; };
            const auto nearAnyFocus = [&](const glm::vec3& p) {
                for (uint32 i = 0; i < focusCount; ++i)
                    if (nearPoint(focus[i], p))
                        return true;
                for (const glm::vec3& c : m_focusClusters)
                    if (nearPoint(c, p))
                        return true;
                return false; };
            for (const EntityPtr& e : Globals::world.rootEntities())
            {
                if (focusCount + (uint32)m_focusClusters.size() >= World::MaxSimLodFocus)
                    break;
                const GameUnitComponent* u = getComponent<GameUnitComponent>(e.get());
                if (!u || u->puppet || !u->alive() || (m_coop && u->team == CoopAiTeam))
                    continue;
                if (!nearAnyFocus(e->pos))
                    m_focusClusters.push_back(e->pos);
            }
            // Shield bubbles as zones, so a unit in a far field stays selected.
            m_fieldZones.clear();
            m_structures.collectShieldBubbles(m_fieldZones, World::MaxSimLodZones - 1);
            // The Base area as one more zone, so a demon around the Base keeps ticking.
            constexpr float c_baseZoneMargin = 20.0f;
            m_simLodZones.assign(m_fieldZones.begin(), m_fieldZones.end());
            for (const StructureSystem::Ref& base : m_structures.structures())
            {
                if (base.type != EStructureType::Base || !base.state || base.state->blueprint || base.onShip)
                    continue;
                float reach = 0.0f;
                for (const StructureSystem::Ref& s : m_structures.structures())
                    if (s.state && s.state->team == base.state->team && !s.state->blueprint && !s.onShip)
                    {
                        const glm::vec2 d(s.entity->pos.x - base.entity->pos.x, s.entity->pos.z - base.entity->pos.z);
                        reach = glm::max(reach, glm::dot(d, d));
                    }
                m_simLodZones.push_back(glm::vec4(base.entity->pos, std::sqrt(reach) + c_baseZoneMargin));
                break; // one base area (the co-op Base)
            }
            Globals::world.setSimLodZones(m_simLodZones.data(), (uint32)m_simLodZones.size());
            GameUnitParams& unit = Globals::settings.game.unitParams;
            const int zones = m_sandboxWorld ? (int)glm::min(m_fieldZones.size(), (size_t)64) : 0;
            for (int i = 0; i < zones; ++i)
            {
                unit.fieldZones[i][0] = m_fieldZones[i].x;
                unit.fieldZones[i][1] = m_fieldZones[i].y;
                unit.fieldZones[i][2] = m_fieldZones[i].z;
                unit.fieldZones[i][3] = m_fieldZones[i].w;
            }
            unit.fieldZoneCount = zones;
            unit.fieldZoneTeam = 0;
        }
        for (const glm::vec3& c : m_focusClusters)
            if (focusCount < World::MaxSimLodFocus)
                focus[focusCount++] = c;
        Globals::world.setSimLodFocus(focus, focusCount);
    }
    stampLightRules();
    {
        // Staff lights: every player (ours and the client twins), for the units' shadow form.
        GameUnitParams& unit = Globals::settings.game.unitParams;
        int count = 0;
        const auto add = [&](const glm::vec3& pos)
        {
            float* light = unit.lightPoints[count++];
            light[0] = pos.x;
            light[1] = pos.y;
            light[2] = pos.z;
            light[3] = m_settings.staffLightRadius;
        };
        if (m_sandboxWorld && m_settings.staffLightRadius > 0.0f)
        {
            add(m_player.bodyPos());
            for (const auto& [id, p] : m_clientPlayers)
                if (p && count < 8)
                    add(p->pos);
        }
        unit.lightPointCount = count;
    }
    tickBeacon(deltaSec);
    tickFogEffects(deltaSec);
    tickLightning(deltaSec);
    tickFaction(deltaSec);

    if (m_isClient)
    {
        // Our team is the server's assignment, read off our capsule's puppet component.
        if (m_player.team() != m_team)
        {
            m_team = m_player.team();
            Globals::settings.game.unitParams.localTeam = m_team;
            m_player.setRespawnPos(teamStartPos((uint8)m_team));
            Log::info("We are team " + oc::to_string(m_team));
        }
        tickBaseHealing(deltaSec);
        tickMedicHealing(deltaSec);
        m_structures.tickMirror(deltaSec);
        // Here, not in updateWindowed: the begin-frame job resets light records.
        m_npcs.drawBeamLights();
        GameProjectileComponent::drawImpactLights();
        submitNavFeed(deltaSec);
        submitWorldLabels(deltaSec);
        return;
    }

    if (m_sandboxWorld && !m_siteFound)
        tickBaseSite(deltaSec);
    const glm::vec3 playerPos = m_player.bodyPos();
    m_matchTime += deltaSec;
    stampLightRules();
    m_structures.tickAuthority(playerPos, deltaSec);
    tickStaffBeam(deltaSec); // after the structures' cones (publishSearchlights resets the list)
    m_npcs.drawBeamLights();
    GameProjectileComponent::drawImpactLights();
    tickBaseHealing(deltaSec);
    tickMedicHealing(deltaSec);
    tickPlayerMelee(deltaSec);
    tickFollowers(deltaSec);

    // Materials loop: refill from nearby own-team stores, invest into nearby blueprints.
    {
        ProfileScope materialsScope("Player materials", EProfileCategory::Game);
        const auto tickPlayerMaterials = [&](const glm::vec3& pos, uint8 team, float& materials)
        {
            materials += m_structures.takeStoredMinerals(pos, m_settings.refillRadius, team,
                glm::min(m_settings.refillRate * deltaSec, m_player.materialsMax() - materials));
            materials -= m_structures.fundNearbyBlueprint(pos, m_settings.buildRadius, team,
                glm::min(m_settings.playerBuildRate * deltaSec, materials), false, FLT_MAX, true);
        };
        float serverMaterials = m_player.materials();
        tickPlayerMaterials(playerPos, (uint8)m_team, serverMaterials);
        m_player.setMaterials(serverMaterials);
        // Client twins: the puppet component holds the inventory and the team (claims never apply the team).
        const float materialsMax = glm::max(m_player.materialsMax(), 1e-3f);
        for (const auto& [id, p] : m_clientPlayers)
            if (p)
                if (const PhysicsComponent* pc = getComponent<PhysicsComponent>(p.get()); pc && pc->body.isValid())
                    if (GameUnitComponent* unit = getComponent<GameUnitComponent>(p.get()))
                    {
                        float materials = glm::clamp(unit->materialsFrac, 0.0f, 1.0f) * materialsMax;
                        tickPlayerMaterials(pc->body.getPosition(), requestTeam(id), materials);
                        unit->materialsFrac = materials / materialsMax;
                        unit->team = requestTeam(id);
                    }
    }

    // Drains what the unit sim queued (shots, deaths) and runs production.
    m_npcs.service(m_structures);
    for (const StructureSystem::GuardArrow& arrow : m_structures.guardArrows())
        m_npcs.addBeam(arrow.from, arrow.to, NpcSystem::EBeamKind::Arrow, arrow.arc);
    m_structures.guardArrows().clear();
    for (const StructureSystem::CannonShot& shot : m_structures.cannonShots())
        if (shot.kind == StructureSystem::EShotKind::Bolt)
            m_npcs.fireBallistaBolt(shot.from, shot.velocity, shot.team, shot.pierce);
        else if (shot.kind == StructureSystem::EShotKind::Fireball)
            m_npcs.fireMageFireball(shot.from, shot.velocity, shot.team);
        else
            m_npcs.fireCannonShell(shot.from, shot.velocity, shot.team, shot.power);
    m_structures.cannonShots().clear();
    // Ammo store blasts: light bursts, a flash and the crash.
    for (const StructureSystem::Blast& blast : m_structures.blasts())
    {
        if (m_blastPuff == UINT32_MAX)
            m_blastPuff = Globals::particleSystem.createPuffStream("Effects/ammo_blast.pfx");
        for (int k = 0; k < 4; ++k)
            Globals::particleSystem.emitPuff(m_blastPuff, blast.pos + glm::vec3(glm::linearRand(-1.0f, 1.0f), 0.5f * (float)k, glm::linearRand(-1.0f, 1.0f)) * 0.5f);
        GameSound::post(EGameSound::StructureCollapse, blast.pos, 1.6f, 3.0f);
        GameSound::post(EGameSound::SplashImpact, blast.pos, 2.0f, glm::max(blast.radius * 0.5f, 1.0f));
    }
    m_structures.blasts().clear();
    if (m_isServer) // strikes are visuals only: broadcast this frame's
    {
        ProfileScope beamScope("Strike broadcast", EProfileCategory::Game);
        for (const NpcSystem::Beam& beam : m_npcs.newBeams())
        {
            uint8 buffer[32];
            NetWriter writer(buffer);
            writer.write<uint8>((uint8)beam.kind);
            writer.write<float>(beam.from.x); writer.write<float>(beam.from.y); writer.write<float>(beam.from.z);
            writer.write<float>(beam.to.x);   writer.write<float>(beam.to.y);   writer.write<float>(beam.to.z);
            writer.write<float>(beam.arc); // an arrow's arc (0 for the others)
            Globals::networkManager.fireNetworkEvent("GLt", writer.data());
        }
    }
    if (m_coop && Globals::networkManager.role() != ENetRole::Client)
        tickCoopWeather(deltaSec);
    // The Base is the waves' home. No wave comes while no built Base stands.
    bool baseBuilt = !m_sandboxWorld;
    if (m_sandboxWorld)
        for (const StructureSystem::Ref& ref : m_structures.structures())
            if (ref.type == EStructureType::Base && ref.state->team == 0)
            {
                m_basePos = ref.entity->pos - glm::vec3(0.0f, StructureSystem::spawnHeightOf(EStructureType::Base), 0.0f);
                baseBuilt = !ref.state->blueprint;
                break;
            }
    if (m_coop && m_settings.coopEnemies && m_siteFound && baseBuilt)
    {
        ProfileScope coopScope("Coop waves", EProfileCategory::Game);
        tickWaves(deltaSec);
        tickCoopSpawns();
        tickRaiders(deltaSec);
    }

    submitNavFeed(deltaSec);

    if (m_isServer)
    {
        m_statTimer -= deltaSec;
        if (m_statTimer <= 0.0f)
        {
            sendStats();
            m_statTimer = 0.2f;
        }
        ProfileScope damageScope("Damage flush", EProfileCategory::Game);
        // GDm: damage banked on the client twins is owed to each owner, whose GamePlayer runs the shield rules.
        m_damageTimer -= deltaSec;
        if (m_damageTimer <= 0.0f)
        {
            constexpr int c_maxDamageRecords = 32; // = the engine's client cap; 1 + 32*8 B fits the buffer
            uint32 owedIds[c_maxDamageRecords];
            float owed[c_maxDamageRecords];
            int count = 0;
            for (const auto& [id, p] : m_clientPlayers)
                if (p && count < c_maxDamageRecords)
                    if (GameUnitComponent* unit = getComponent<GameUnitComponent>(p.get()))
                        if (const float damage = unit->takePendingDamage(); damage > 0.0f)
                        {
                            owedIds[count] = id;
                            owed[count] = damage;
                            ++count;
                        }
            if (count > 0)
            {
                uint8 buffer[300];
                NetWriter writer(buffer);
                writer.write<uint8>((uint8)count);
                for (int i = 0; i < count; ++i)
                {
                    writer.write<uint32>(owedIds[i]);
                    writer.write<float>(owed[i]);
                }
                Globals::networkManager.fireNetworkEvent("GDm", writer.data());
            }
            m_damageTimer = 0.1f;
        }
    }
    submitWorldLabels(deltaSec); // the tick's mutations are done: the labels job may read the structures now
}

// ---- the nav feed ----

// The nav feed runs on the post-update batch, which joins before the next frame's Nav update.
void GameMatch::submitNavFeed(float deltaSec)
{
    Globals::jobSystem.submitPostUpdate([this, deltaSec] { gatherNavFeed(deltaSec); }, { "Game nav feed", EProfileCategory::Game },
        EJobPriority::Normal, 0, JobSystem::EPostUpdateBatch::Sim);
}

void GameMatch::gatherNavFeed(float deltaSec)
{
    ProfileScope scope("Game nav feed", EProfileCategory::Game);
    // Sliced unit sweep: ceil(n * dt / interval) roots a frame; the lists publish when the cursor wraps.
    // Culling tests against the team cell hash of the previous cycle (one interval stale).
    const float cell = glm::max(m_settings.navUnitSourceReach, 8.0f);
    const auto cellKey = [&](const glm::vec3& p) {
        return (uint64)(uint32)(int)glm::floor(p.x / cell) << 32 | (uint32)(int)glm::floor(p.z / cell); };
    // A unit is a source only while another team stands in its 3x3 cells.
    const auto otherTeamNear = [&](const glm::vec3& p, uint8 team) {
        const int cx = (int)glm::floor(p.x / cell), cz = (int)glm::floor(p.z / cell);
        const uint8 own = uint8(1u << team);
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx)
                if (m_navCellTeams.find((uint64)(uint32)(cx + dx) << 32 | (uint32)(cz + dz)) & ~own)
                    return true;
        return false; };
    const oc::vector<EntityPtr>& units = Globals::world.rootEntities();
    const uint32 n = m_isClient ? 0u : (uint32)units.size();
    if (n > 0)
    {
        const float interval = glm::max(Globals::navSystem.rebuildInterval(), 1e-3f);
        const uint32 slice = glm::max((uint32)glm::ceil((float)n * deltaSec / interval), 1u);
        const uint32 end = glm::min(n, m_navFeedCursor + slice);
        for (uint32 i = m_navFeedCursor; i < end; ++i)
        {
            Entity* e = units[i].get();
            const GameUnitComponent* u = getComponent<GameUnitComponent>(e);
            if (!u || u->puppet || !u->alive() || u->team >= Nav::MaxTeams)
                continue;
            m_navCellTeamsNext.orTeams(cellKey(e->pos), uint8(1u << u->team));
            if (otherTeamNear(e->pos, (uint8)u->team))
                m_navUnitSources[u->team].push_back(Nav::NavSource{ e->pos, glm::max(u->bodyRadius, 0.25f), 0, 3 });
            // Pre-emption point every 256 roots, so High work gets through.
            if ((i & 255) == 255)
                Globals::jobSystem.preemptionPoint();
        }
        m_navFeedCursor = end;
        if (m_navFeedCursor < n)
            return; // mid-cycle: nothing publishes this frame
    }

    // Cycle end: players into the hash, obstacles and sources, then the publish.
    Globals::jobSystem.preemptionPoint();
    m_navFeedCursor = 0;
    const auto markPlayer = [&](Entity* e, uint8 team) {
        if (e && team < Nav::MaxTeams)
            m_navCellTeamsNext.orTeams(cellKey(e->pos), uint8(1u << team)); };
    markPlayer(m_player.entity(), (uint8)m_team);
    for (const auto& [id, p] : m_clientPlayers)
        markPlayer(p.get(), (uint8)requestTeam(id));
    m_navCellTeams.swap(m_navCellTeamsNext);
    m_navCellTeamsNext.clear();
    // Obstacles: structure footprints over the border ring.
    m_navObstacles.assign(m_wallObstacles.begin(), m_wallObstacles.end());
    for (oc::vector<Nav::NavSource>& v : m_navSources)
        v.clear();
    for (const StructureSystem::Ref& s : m_structures.structures())
    {
        // Walk-through pieces (cables, crossings, solars) and rubble are no obstacle and no source.
        if (isWalkThrough(s.type) || s.state->rubble)
            continue;
        if (s.onShip && !m_structures.shipJoined())
            continue;
        const float half = StructureSystem::footprintCellsOf(s.type) * StructureSystem::GridCellSize * 0.5f;
        const glm::vec2 c(s.entity->pos.x, s.entity->pos.z);
        // Walls are breachable: the field routes through one only where the detour is longer.
        // A higher TIER costs the enemy more to breach ("Wall and gate breach cost (x)"): it prefers a lower wall or a gate.
        const uint8 breach = isBreachable(s.type) && !s.state->blueprint
            ? (uint8)glm::clamp((int)std::lround((float)m_structures.wallBreachCost()
                * StructureSystem::tierPick(Globals::settings.game.structures.wallTierBreach, s.state->tier)), 1, 254) : (uint8)0;
        // A built gate and a ship rail are open for their own team; the enemy still breaches them.
        const uint8 ownBit = s.state->team < Nav::MaxTeams ? uint8(1u << s.state->team) : uint8(0);
        const uint8 openFor = (s.type == EStructureType::Gate || s.type == EStructureType::ShipRail) && !s.state->blueprint ? ownBit : uint8(0);
        // A Walkway is a wall for its own team; the enemy's field keeps it breachable.
        const uint8 wallFor = s.type == EStructureType::Walkway ? ownBit : uint8(0);
        m_navObstacles.push_back(Nav::NavObstacle{ c - half, c + half, breach, openFor, wallFor });
        // A landed ship's rail pieces are edge walls for its own team.
        if (s.type == EStructureType::ShipRail && !s.state->blueprint && s.onShip)
            if (const uint8 sides = m_structures.railWorldSides(s))
            {
                Nav::NavObstacle edge{ c - half, c + half, 0, 0, ownBit };
                edge.edges = sides;
                m_navObstacles.push_back(edge);
            }
        // Sources: alive structures, not the invulnerable Base. Clients get obstacles only.
        if (m_isClient || s.state->invulnerable || !s.state->alive() || s.state->team >= Nav::MaxTeams)
            continue;
        m_navSources[s.state->team].push_back(Nav::NavSource{
            s.entity->pos, glm::max(s.state->meleeRadius, half), s.state->structureId, 0 });
    }
    // Enemy units are targets too; the sliced sweep above collected them.
    for (uint32 t = 0; t < Nav::MaxTeams; ++t)
    {
        m_navSources[t].insert(m_navSources[t].end(), m_navUnitSources[t].begin(), m_navUnitSources[t].end());
        m_navUnitSources[t].clear();
    }
    // Player bodies (puppets) are targets too: our capsule + every client twin.
    const auto addPlayer = [&](Entity* e, uint8 team)
    {
        if (!e || team >= Nav::MaxTeams)
            return;
        const PhysicsComponent* pc = getComponent<PhysicsComponent>(e);
        if (!pc || !pc->body.isValid())
            return;
        m_navSources[team].push_back(Nav::NavSource{ pc->body.getPosition(), 0.5f, 0, 1 });
    };
    if (!m_isClient)
    {
        addPlayer(m_player.entity(), (uint8)m_team);
        for (const auto& [id, p] : m_clientPlayers)
            addPlayer(p.get(), requestTeam(id));
    }
    // The Nav setters, on the job.
    Globals::jobSystem.preemptionPoint(); // lists complete, publish not started
    {
        ProfileScope publishScope("Game nav publish", EProfileCategory::Game);
        Globals::navSystem.setObstacles(m_navObstacles);
        for (uint32 t = 0; t < Nav::MaxTeams; ++t)
            Globals::navSystem.setTeamSources(t, m_navSources[t]);
    }
}

// ---- the player ticks ----

void GameMatch::tickPlayerMelee(float deltaSec)
{
    // Authority only. Each player capsule grinds adjacent enemy units (never puppets).
    if (m_settings.meleeDps <= 0.0f || m_settings.meleeRadius <= 0.0f)
        return;
    ProfileScope scope("Player melee", EProfileCategory::Game);
    const auto meleeAround = [&](const glm::vec3& pos, uint8 team)
    {
        Globals::spatialIndex.forEachInSphere(glm::dvec3(pos), m_settings.meleeRadius, SpatialLayer_Render, [&](uint64 user)
        {
            Entity* other = reinterpret_cast<Entity*>(user);
            GameUnitComponent* u = getComponent<GameUnitComponent>(other);
            if (!u || u->puppet || u->team == team || !u->alive())
                return;
            // Centre distance in XZ, as the units' own melee probes measure it.
            const glm::vec2 d = glm::vec2(other->pos.x, other->pos.z) - glm::vec2(pos.x, pos.z);
            if (glm::dot(d, d) <= m_settings.meleeRadius * m_settings.meleeRadius)
                u->damage(m_settings.meleeDps * deltaSec);
        });
    };
    meleeAround(m_player.bodyPos(), (uint8)m_team);
    for (const auto& [id, p] : m_clientPlayers)
        if (p)
            if (const PhysicsComponent* pc = getComponent<PhysicsComponent>(p.get()); pc && pc->body.isValid())
                meleeAround(pc->body.getPosition(), requestTeam(id));
}

void GameMatch::tickStaffBeam(float deltaSec)
{
    if (!m_beamHeld || !m_player.entity() || m_player.energy() <= 0.0f || m_settings.staffBeamRange <= 0.0f)
        return;
    GameUnitParams& unit = Globals::settings.game.unitParams;
    if (glm::dot(m_beamDir, m_beamDir) < 1e-4f || unit.lightConeCount >= GameUnitParams::MaxLightCones)
        return;
    m_player.drain(m_settings.staffBeamLightPerSec * deltaSec);
    // One 3D cone along the aim is both the damage area and the light.
    const glm::vec3 axis = glm::normalize(m_beamDir);
    const glm::vec3 staff = m_player.bodyPos() + glm::vec3(0.0f, 1.2f, 0.0f);
    const glm::vec3 from = staff + axis * 0.6f;
    const float halfAngle = glm::radians(glm::clamp(m_settings.staffBeamHalfAngleDeg, 0.5f, 85.0f));
    float* cone = unit.lightCones[unit.lightConeCount++];
    cone[0] = from.x;
    cone[1] = from.z;
    cone[2] = m_settings.staffBeamRange;
    cone[3] = axis.x;
    cone[4] = axis.z;
    cone[5] = std::cos(halfAngle);
    cone[6] = (float)m_team;
    cone[7] = m_settings.staffBeamDps;
    cone[8] = from.y;
    cone[9] = axis.y;
    cone[10] = 1.0f; // a 3D cone
    const glm::vec3 color(1.0f, 0.92f, 0.7f);
    Globals::rendererVK.addLightInfo(SpotLight(from, m_settings.staffBeamRange, color,
        Globals::settings.game.structureParams.searchlightIntensity * 0.4f, axis, halfAngle, 0.15f));
    // The core: a thin column, turned 180 degrees so its fade reads as a beam toward the camera.
    Globals::rendererVK.addLightInfo(BeamLight(from + axis * (m_settings.staffBeamRange * 0.5f), 5.0f, color, 2.0f,
        -axis, 0.08f, m_settings.staffBeamRange, m_settings.staffBeamRange * 0.3f));
}

void GameMatch::spawnShip(EShipType type, const glm::vec3& deckPos, float yaw)
{
    m_ship.spawn(type, deckPos, yaw);
    m_structures.setShipLayout(m_ship.layout());
    m_shipBoxRevision = m_structures.shipRevision() - 1; // the new body gets the deck's structure boxes on the next tick
}

void GameMatch::tickShip(float deltaSec)
{
    m_shipNoteTimer = glm::max(m_shipNoteTimer - deltaSec, 0.0f);
    if (!m_ship.exists())
    {
        m_piloting = m_helmSeated = false;
        m_player.clearSeat();
        m_player.setPlatform(glm::vec3(0.0f), false);
        m_player.setControlsLocked(false);
        m_structures.setShipPose(false, glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), false);
        return;
    }
    // At the helm the keys are the ship's.
    GameShip::Input input;
    const Input& keys = Globals::input;
    const bool focused = keys.isWindowHasFocus() && Globals::ui.isViewportFocused() && !m_player.cameraDetached();
    if (m_piloting && focused)
    {
        input.piloted = true;
        input.throttle = (keys.isKeyDown(SDL_Scancode::SDL_SCANCODE_W) ? 1.0f : 0.0f) - (keys.isKeyDown(SDL_Scancode::SDL_SCANCODE_S) ? 1.0f : 0.0f);
        input.turn = (keys.isKeyDown(SDL_Scancode::SDL_SCANCODE_A) ? 1.0f : 0.0f) - (keys.isKeyDown(SDL_Scancode::SDL_SCANCODE_D) ? 1.0f : 0.0f);
        input.climb = (keys.isKeyDown(SDL_Scancode::SDL_SCANCODE_SPACE) ? 1.0f : 0.0f) - (keys.isKeyDown(SDL_Scancode::SDL_SCANCODE_LCTRL) ? 1.0f : 0.0f);
        input.brake = keys.isKeyDown(SDL_Scancode::SDL_SCANCODE_X);
    }
    else if (m_piloting)
        input.piloted = true; // the window lost focus: the lever holds, nothing steers
    m_ship.tick(deltaSec, input, [this](float x, float z, float fallback) { return groundY(x, z, fallback); });

    // The structures on the deck follow the ship; its body carries their boxes while it flies.
    m_structures.setShipPose(true, m_ship.position(), m_ship.rotation(), m_ship.landed());
    m_structures.tickShipStructures();
    if (m_structures.shipRevision() != m_shipBoxRevision)
    {
        m_shipBoxRevision = m_structures.shipRevision();
        oc::vector<GameShip::Box> boxes;
        m_structures.shipColliderBoxes(boxes);
        m_ship.setStructureBoxes(boxes);
    }
    if (m_ship.landed()) // the home site: where it stands
    {
        m_hasShipHome = true;
        m_shipHome = m_ship.landedPos();
        m_shipHomeTurns = m_ship.quarterTurns();
    }

    // At the helm the player is seated every tick. A death unseats it, which lets go of the helm.
    if (!m_player.entity())
        return;
    if (m_piloting && m_helmSeated && !m_player.seated())
        m_piloting = false;
    m_helmSeated = m_piloting;
    if (m_piloting)
    {
        const glm::vec3 feet = m_ship.toWorld(m_ship.layout().helmLocal());
        m_player.setSeat(feet, m_ship.pointVelocity(feet));
    }
    else
        m_player.clearSeat();
    const glm::vec3 pos = m_player.bodyPos();
    const bool onDeck = m_ship.onDeck(pos);
    m_player.setPlatform(onDeck ? m_ship.pointVelocity(pos) : glm::vec3(0.0f), onDeck);
    m_player.setControlsLocked(m_piloting);
}

// THE LADDER LIFT: at a ladder's foot, walking toward the deck, or on the deck at its top, walking toward the edge, the
// player is carried to the other end and a step off it (0.7 m onto the deck, or away from the deck's side).
void GameMatch::tickLadderLift(float deltaSec)
{
    if (!m_player.entity() || m_piloting)
    {
        m_ladderLift.active = false;
        return;
    }
    const float dt = glm::max(deltaSec, 0.0f);
    if (m_ladderLift.active)
    {
        m_ladderLift.t = glm::min(m_ladderLift.t + dt / glm::max(m_ladderLift.duration, 0.05f), 1.0f);
        // Up (or down) first, then the step across: the climb is straight, like the walkers'.
        const float vertical = glm::smoothstep(0.0f, 0.8f, m_ladderLift.t), across = glm::smoothstep(0.75f, 1.0f, m_ladderLift.t);
        const glm::vec3 feet(glm::mix(m_ladderLift.from.x, m_ladderLift.to.x, across), glm::mix(m_ladderLift.from.y, m_ladderLift.to.y, vertical),
            glm::mix(m_ladderLift.from.z, m_ladderLift.to.z, across));
        m_player.setSeat(feet, glm::vec3(0.0f));
        m_player.setControlsLocked(true);
        if (m_ladderLift.t >= 1.0f)
        {
            m_ladderLift.active = false;
            m_ladderCooldown = 0.6f;
            m_player.clearSeat();
            m_player.setControlsLocked(false);
        }
        m_ladderLastFeet = feet;
        return;
    }
    m_ladderCooldown = glm::max(m_ladderCooldown - dt, 0.0f);
    const glm::vec3 feet = m_player.feetPos();
    // The WISH, not the motion: a player at the foot walks into the deck's side and does not move.
    const glm::vec2 moved = m_player.moveWish();
    m_ladderLastFeet = feet;
    if (m_ladderCooldown > 0.0f)
        return;
    constexpr float c_reach = 0.9f, c_heightSlack = 0.8f, c_walkInto = 0.5f, c_stepOff = 0.7f, c_climbSpeed = 3.0f;
    for (const StructureSystem::Ladder& ladder : m_structures.ladders())
    {
        const glm::vec2 out = ladder.out;
        const glm::vec2 here(feet.x, feet.z), edge(ladder.top.x, ladder.top.z);
        if (glm::distance(here, edge) > c_reach)
            continue;
        const bool atFoot = glm::abs(feet.y - ladder.bottom.y) < c_heightSlack && glm::dot(moved, -out) > c_walkInto;
        const bool atTop = glm::abs(feet.y - ladder.top.y) < c_heightSlack && glm::dot(moved, out) > c_walkInto;
        if (!atFoot && !atTop)
            continue;
        m_ladderLift.active = true;
        m_ladderLift.t = 0.0f;
        m_ladderLift.from = glm::vec3(edge.x + out.x * 0.35f, atFoot ? ladder.bottom.y : ladder.top.y, edge.y + out.y * 0.35f);
        m_ladderLift.to = atFoot ? ladder.top - glm::vec3(out.x, 0.0f, out.y) * c_stepOff : ladder.bottom + glm::vec3(out.x, 0.0f, out.y) * c_stepOff;
        m_ladderLift.duration = glm::abs(ladder.top.y - ladder.bottom.y) / c_climbSpeed + 0.4f;
        return;
    }
}

const char* GameMatch::shipLandingSite(const glm::vec3& at, int turns, glm::vec3& outCentre) const
{
    const glm::vec3 centre = GameShip::snapCentre(at);
    const glm::quat rot = glm::angleAxis(GameShip::yawOfQuarterTurns(turns), glm::vec3(0.0f, 1.0f, 0.0f));
    constexpr float c_tile = StructureSystem::GridCellSize;
    const ShipLayout& layout = m_ship.layout();
    const bool water = Globals::physics.isWaterActive();
    float high = -FLT_MAX, low = FLT_MAX;
    const char* why = nullptr;
    layout.forEachCell([&](int cx, int cz)
    {
        if (why)
            return;
        const glm::vec3 w = centre + rot * glm::vec3(((float)cx + 0.5f) * c_tile, 0.0f, ((float)cz + 0.5f) * c_tile);
        const float h = m_structures.groundHeightAt(w.x, w.z, -FLT_MAX);
        if (h == -FLT_MAX)
            why = "no ground";
        else if (water && Globals::physics.sampleWaterHeight(w.x, w.z) > h + 0.05f)
            why = "water";
        high = glm::max(high, h);
        low = glm::min(low, h);
    });
    if (why)
        return why;
    // Deck top at the highest ground; the hull may not hang in the air on the low side.
    if (high - low > layout.keelDepth() - 1.0f)
        return "too steep";
    outCentre = glm::vec3(centre.x, high + 0.05f, centre.z);
    // Trees and rocks through hull or deck: one box per run of rows of equal width.
    for (int row = 0; row < layout.rows();)
    {
        const int width = layout.rowWidth(row);
        int last = row;
        while (last + 1 < layout.rows() && layout.rowWidth(last + 1) == width)
            ++last;
        const float z0 = layout.bowZ() + (float)row * c_tile, z1 = layout.bowZ() + (float)(last + 1) * c_tile;
        const float x0 = (float)layout.rowFirstCell(row) * c_tile, x1 = x0 + (float)width * c_tile;
        const glm::vec3 a = rot * glm::vec3(x0 + 0.1f, 0.0f, z0 + 0.1f);
        const glm::vec3 b = rot * glm::vec3(x1 - 0.1f, 0.0f, z1 - 0.1f);
        const glm::vec3 boxMin = glm::min(a, b), boxMax = glm::max(a, b);
        const glm::vec3 boxCenter(centre.x + (boxMin.x + boxMax.x) * 0.5f, (low + high + 3.0f) * 0.5f, centre.z + (boxMin.z + boxMax.z) * 0.5f);
        const glm::vec3 boxHalf((boxMax.x - boxMin.x) * 0.5f, (high + 3.0f - low) * 0.5f, (boxMax.z - boxMin.z) * 0.5f);
        if (Globals::physics.overlapBoxAny(boxCenter, boxHalf, PhysicsLayers::bit("Vegetation")))
            return "trees in the way";
        row = last + 1;
    }
    if (!m_structures.shipLandingClear(outCentre, turns))
        return "buildings in the way";
    return nullptr;
}

void GameMatch::toggleShipLanding()
{
    if (!m_ship.exists())
        return;
    if (m_ship.grounded()) // landed, or on its way down: lift off (from there)
    {
        m_landPlacing = false;
        m_ship.takeOff();
        return;
    }
    if (m_landPlacing)
    {
        m_landPlacing = false;
        return;
    }
    // The ghost starts in the home's turn, else the ship's own.
    m_landPlacing = true;
    m_landPlaceTurns = m_hasShipHome ? m_shipHomeTurns : GameShip::quarterTurnsOf(m_ship.yaw());
    m_landCacheTurns = -1;
}

void GameMatch::updateLandPlacement(const Camera& camera, bool confirmEdge, bool rmbEdge)
{
    if (!m_piloting || !m_ship.exists() || m_ship.grounded() || rmbEdge)
    {
        m_landPlacing = false;
        return;
    }
    GameHud& hud = Globals::gameHud;
    // Q / E: a quarter turn.
    const Input& input = Globals::input;
    const bool focused = input.isWindowHasFocus() && Globals::ui.isViewportFocused();
    static constexpr SDL_Scancode c_turnKeys[2] = { SDL_Scancode::SDL_SCANCODE_Q, SDL_Scancode::SDL_SCANCODE_E };
    for (int k = 0; k < 2; ++k)
    {
        const bool down = focused && input.isKeyDown(c_turnKeys[k]);
        if (down && !m_landRotKeyWasDown[k])
            m_landPlaceTurns = (m_landPlaceTurns + (k == 0 ? 1 : 3)) & 3;
        m_landRotKeyWasDown[k] = down;
    }
    // The crosshair on the terrain (the ship's deck never blocks this aim).
    const Ray ray = camera.screenToRay(Globals::ui.getViewportRect(), m_mousePos);
    constexpr float c_reach = 400.0f;
    const PhysicsWorld::RayHit hit = Globals::physics.castRayClosest(ray.origin, ray.dir * c_reach, PhysicsLayers::bit("Terrain"));
    if (!hit.hit)
    {
        hud.setCounterText("Hint|Ship", "aim at the ground", glm::vec3(1.0f, 0.9f, 0.5f));
        return;
    }
    // The ghost centre is the deck's middle line under the crosshair.
    const glm::quat rot = glm::angleAxis(GameShip::yawOfQuarterTurns(m_landPlaceTurns), glm::vec3(0.0f, 1.0f, 0.0f));
    glm::vec3 at = hit.point - rot * glm::vec3(m_ship.layout().centreX(), 0.0f, 0.0f);
    at = GameShip::snapCentre(at);
    // The home site pulls the ghost within 8 m, in the home's turn.
    const bool home = m_hasShipHome && m_landPlaceTurns == m_shipHomeTurns
        && glm::length(glm::vec2(at.x - m_shipHome.x, at.z - m_shipHome.z)) < 8.0f;
    if (home)
        at = m_shipHome;
    // Site test (one ray per deck tile), only when the place or the turn changed.
    if (at.x != m_landCacheAt.x || at.z != m_landCacheAt.z || m_landPlaceTurns != m_landCacheTurns)
    {
        m_landCacheAt = at;
        m_landCacheTurns = m_landPlaceTurns;
        m_landCacheWhy = shipLandingSite(at, m_landPlaceTurns, m_landCacheCentre);
    }
    const char* why = m_landCacheWhy;
    constexpr float c_viewRange = 300.0f;
    const float distance = glm::length(glm::vec2(at.x - m_ship.position().x, at.z - m_ship.position().z));
    if (!why && distance > c_viewRange)
        why = "too far";
    // A good site beyond the land distance shows yellow: fly closer first.
    const float reach = glm::max(Globals::settings.game.ship.landDistance, 2.0f);
    const bool outOfReach = !why && distance > reach;
    const glm::vec3 shown = why ? glm::vec3(at.x, hit.point.y, at.z) : m_landCacheCentre;
    drawShipFootprint(shown, m_landPlaceTurns, packColor(why ? glm::vec3(1.0f, 0.3f, 0.2f)
        : outOfReach ? glm::vec3(1.0f, 0.85f, 0.3f) : home ? glm::vec3(0.4f, 0.8f, 1.0f) : glm::vec3(0.3f, 1.0f, 0.4f)));
    if (outOfReach)
        hud.setCounterText("Hint|Ship", oc::format("fly closer: {:.0f} m", distance - reach), glm::vec3(1.0f, 0.85f, 0.4f));
    else
        hud.setCounterText("Hint|Ship", why ? why : home ? "LMB: land home" : "LMB: land  Q/E: turn",
            why ? glm::vec3(1.0f, 0.45f, 0.35f) : glm::vec3(0.6f, 1.0f, 0.6f));
    if (confirmEdge && !why && !outOfReach)
    {
        m_ship.land(m_landCacheCentre, m_landPlaceTurns);
        m_landPlacing = false;
    }
}

void GameMatch::drawShipFootprint(const glm::vec3& centre, int turns, uint32 color) const
{
    // Deck outline and the bow line.
    const glm::quat rot = glm::angleAxis(GameShip::yawOfQuarterTurns(turns), glm::vec3(0.0f, 1.0f, 0.0f));
    constexpr float c_tile = StructureSystem::GridCellSize;
    const glm::vec3 lift(0.0f, 0.3f, 0.0f);
    const auto world = [&](float x, float z) { return centre + lift + rot * glm::vec3(x, 0.0f, z); };
    const ShipLayout& layout = m_ship.layout();
    layout.forEachCell([&](int cx, int cz)
    {
        const float x0 = (float)cx * c_tile, x1 = x0 + c_tile, z0 = (float)cz * c_tile, z1 = z0 + c_tile;
        if (!layout.deckCell(cx + 1, cz))
            Globals::rendererVK.addDebugLine(world(x1, z0), world(x1, z1), color);
        if (!layout.deckCell(cx - 1, cz))
            Globals::rendererVK.addDebugLine(world(x0, z0), world(x0, z1), color);
        if (!layout.deckCell(cx, cz + 1))
            Globals::rendererVK.addDebugLine(world(x0, z1), world(x1, z1), color);
        if (!layout.deckCell(cx, cz - 1))
            Globals::rendererVK.addDebugLine(world(x0, z0), world(x1, z0), color);
    });
    Globals::rendererVK.addDebugLine(world(layout.centreX(), 0.0f), world(layout.centreX(), layout.bowZ() - 6.0f), color);
}

void GameMatch::requestShipPlace(EStructureType type, const glm::vec3& local, int turn)
{
    if (m_isClient)
        return;
    m_structures.queueShipPlaceRequest(type, local, (uint8)m_team, turn);
}

void GameMatch::drawShipGhost(EStructureType type, const glm::vec3& local, uint32 color) const
{
    const float half = StructureSystem::footprintCellsOf(type) * StructureSystem::GridCellSize * 0.5f;
    const float height = StructureSystem::spawnHeightOf(type) * 2.0f;
    const glm::vec3 corner[4] = { local + glm::vec3(-half, 0.0f, -half), local + glm::vec3(half, 0.0f, -half),
        local + glm::vec3(half, 0.0f, half), local + glm::vec3(-half, 0.0f, half) };
    for (int i = 0; i < 4; ++i)
    {
        const glm::vec3& a = corner[i];
        const glm::vec3& b = corner[(i + 1) % 4];
        const glm::vec3 up(0.0f, height, 0.0f);
        Globals::rendererVK.addDebugLine(m_ship.toWorld(a), m_ship.toWorld(b), color);
        Globals::rendererVK.addDebugLine(m_ship.toWorld(a + up), m_ship.toWorld(b + up), color);
        Globals::rendererVK.addDebugLine(m_ship.toWorld(a), m_ship.toWorld(a + up), color);
    }
}

void GameMatch::updateShipHud()
{
    GameHud& hud = Globals::gameHud;
    if (!m_ship.exists() || !m_player.entity())
    {
        hud.removeCounter("Hint|Ship");
        return;
    }
    if (m_piloting && m_landPlacing)
        return;
    if (m_piloting && m_shipNoteTimer > 0.0f && m_shipNote)
        hud.setCounterText("Hint|Ship", m_shipNote, glm::vec3(1.0f, 0.45f, 0.35f));
    else if (m_piloting && m_ship.grounded())
        hud.setCounterText("Hint|Ship", m_ship.landed() ? "landed  L: lift" : "landing  L: lift", glm::vec3(0.6f, 1.0f, 0.6f));
    else if (m_piloting)
    {
        // Short: the counter's column is narrow (a long line ran over its own label).
        char text[64];
        if (m_ship.sailing())
            snprintf(text, sizeof(text), "sail %d%% %.0fm/s", (int)glm::round(m_ship.throttle() * 100.0f), m_ship.speed());
        else
            snprintf(text, sizeof(text), "fly %d%% %.0fm/s %.0fm", (int)glm::round(m_ship.throttle() * 100.0f), m_ship.speed(), m_ship.height());
        hud.setCounterText("Hint|Ship", text, m_ship.sailing() ? glm::vec3(0.5f, 0.75f, 1.0f) : glm::vec3(1.0f, 0.9f, 0.5f));
    }
    else if (m_ship.onDeck(m_player.bodyPos()))
        hud.setCounterText("Hint|Ship", "F at the deck: pilot", glm::vec3(1.0f, 0.9f, 0.5f));
    else
        hud.removeCounter("Hint|Ship");
}

void GameMatch::tickFollowers(float deltaSec)
{
    m_followTimer -= deltaSec;
    if (m_followTimer > 0.0f)
        return;
    m_followTimer = 0.5f;
    ProfileScope scope("Followers", EProfileCategory::Game);
    struct Leader { glm::vec3 pos; uint8 team; };
    oc::small_vector<Leader, 8> leaders;
    if (m_player.entity())
        leaders.push_back({ m_player.bodyPos(), (uint8)m_team });
    for (const auto& [id, p] : m_clientPlayers)
        if (p)
            if (const PhysicsComponent* pc = getComponent<PhysicsComponent>(p.get()); pc && pc->body.isValid())
                leaders.push_back({ pc->body.getPosition(), requestTeam(id) });
    oc::vector<EntityPtr>& followers = m_npcs.followers();
    for (size_t i = 0; i < followers.size(); ++i)
    {
        GameUnitComponent* u = getComponent<GameUnitComponent>(followers[i].get());
        if (!u || !u->alive())
        {
            followers[i] = oc::move(followers.back()); // dead: off the list (its entity goes with the death drain)
            followers.pop_back();
            --i;
            continue;
        }
        const glm::vec3 pos = followers[i]->pos;
        const Leader* leader = nullptr;
        float bestSq = FLT_MAX;
        for (const Leader& l : leaders)
            if (l.team == u->team)
                if (const float dSq = glm::dot(glm::vec2(l.pos.x - pos.x, l.pos.z - pos.z), glm::vec2(l.pos.x - pos.x, l.pos.z - pos.z)); dSq < bestSq)
                {
                    bestSq = dSq;
                    leader = &l;
                }
        // The rally flag replaces the player as leader.
        const bool rally = m_rallyActive && u->team == (uint8)m_team;
        if (!leader && !rally)
            continue; // no player of its team: its AI holds
        const glm::vec3 leaderPos = rally ? m_rallyPos : leader->pos;
        // A stable place per unit on a loose ring around the leader.
        const uint32 hash = (uint32)(reinterpret_cast<uintptr_t>(followers[i].get()) >> 4) * 2654435761u;
        const float angle = (float)(hash >> 8) / (float)(1u << 24) * glm::two_pi<float>();
        const float ring = 2.5f + (float)(hash & 3u) * 1.0f;
        const glm::vec3 place = clampToOpenGround(glm::vec3(leaderPos.x + std::cos(angle) * ring, 0.0f, leaderPos.z + std::sin(angle) * ring));
        const float leaderDist = glm::distance(glm::vec2(pos.x, pos.z), glm::vec2(leaderPos.x, leaderPos.z));
        const bool hunting = u->hasTarget && !u->targetLocked;
        const float placeDist = glm::distance(glm::vec2(pos.x, pos.z), glm::vec2(place.x, place.z));
        if (u->moveOrder && u->targetLocked)
        {
            if (glm::distance(glm::vec2(u->targetPos.x, u->targetPos.z), glm::vec2(place.x, place.z)) > 3.0f)
                u->orderMove(place, /*fresh*/ false); // the player moved on: the order follows
        }
        else if (hunting ? leaderDist > m_settings.followLeash : placeDist > m_settings.followRadius)
            u->orderMove(place, /*fresh*/ false);
    }
}

void GameMatch::tickBaseHealing(float deltaSec)
{
    ProfileScope scope("Base healing", EProfileCategory::Game);
    // Own player only: health is owner-computed, so each instance heals its own capsule.
    if (m_settings.baseHealRate <= 0.0f || m_settings.baseHealRadius <= 0.0f || !m_player.entity())
        return;
    const glm::vec3 pos = m_player.bodyPos();
    for (int i = 0; i < m_structures.structureCount(); ++i)
    {
        if (m_structures.structureType(i) != EStructureType::Base
            || m_structures.structureTeam(i) != (uint8)m_team)
            continue;
        const glm::vec3 basePos = m_structures.structurePos(i);
        if (glm::distance(glm::vec2(pos.x, pos.z), glm::vec2(basePos.x, basePos.z)) <= m_settings.baseHealRadius)
        {
            m_player.heal(m_settings.baseHealRate * deltaSec);
            return; // one Base is enough - never stack multiple
        }
    }
}

// Medic stations heal the own capsule, health and shield battery alike, on every instance.
void GameMatch::tickMedicHealing(float deltaSec)
{
    ProfileScope scope("Medic healing", EProfileCategory::Game);
    const float rate = m_structures.medicHealRate();
    const float radius = m_structures.medicHealRadius();
    if (rate <= 0.0f || radius <= 0.0f)
        return;
    const auto isActiveMedic = [&](int i) {
        return m_structures.structureType(i) == EStructureType::MedicStation
            && !m_structures.structureBlueprint(i) && m_structures.structurePowered(i); };
    const auto inReach = [&](int i, const glm::vec3& p) { // (the radius x its tier's)
        const glm::vec3 m = m_structures.structurePos(i);
        return glm::distance(glm::vec2(p.x, p.z), glm::vec2(m.x, m.z)) <= radius * m_structures.structureTierStat(i); };
    if (m_player.entity())
    {
        const glm::vec3 pos = m_player.bodyPos();
        for (int i = 0; i < m_structures.structureCount(); ++i)
            if (isActiveMedic(i) && m_structures.structureTeam(i) == (uint8)m_team && inReach(i, pos))
            {
                m_player.heal(rate * m_structures.structureTierStat(i) * deltaSec);
                m_player.charge(rate * m_structures.structureTierStat(i) * deltaSec);
                break;
            }
    }
}

// ---- the HUD and the windowed frame ----

void GameMatch::updateHud()
{
    GameHud& hud = Globals::gameHud;
    // Status panel entries are "Group|Label". The group "Hint" is the hint lines at the top centre.
    hud.setBar("Player|Health", m_player.health(), m_player.healthMax(), glm::vec3(0.9f, 0.25f, 0.2f));
    hud.setBar("Player|Staff light", m_player.energy(), m_player.energyMax(), glm::vec3(1.0f, 0.85f, 0.4f));
    hud.setBar("Player|Stone", m_player.materials(), m_player.materialsMax(), glm::vec3(0.7f, 0.68f, 0.64f));
    hud.setBar("Light|Stored", m_structures.gridEnergy(), glm::max(m_structures.gridEnergyCapacity(), 1.0f),
        glm::vec3(1.0f, 0.9f, 0.3f));
    {
        char text[48];
        snprintf(text, sizeof(text), "+%.1f / -%.1f", m_structures.energyGenPerSec(), m_structures.energyUsePerSec());
        hud.setCounterText("Light|In / out per s", text, glm::vec3(1.0f, 0.9f, 0.3f));
    }
    {
        // Workers: the total (red when short of jobs) and what they do now. The breakdown is the authority's.
        const int jobs = m_structures.teamJobs((uint8)m_team), workers = m_structures.teamWorkers((uint8)m_team);
        const glm::vec3 plain(0.8f, 0.9f, 0.75f);
        char text[48];
        if (jobs > workers)
            snprintf(text, sizeof(text), "%d (short %d)", workers, jobs - workers);
        else
            snprintf(text, sizeof(text), "%d", workers);
        hud.setCounterText("Workers|All", text, jobs > workers ? glm::vec3(1.0f, 0.4f, 0.3f) : plain);
        if (!m_isClient)
        {
            const StructureSystem::WorkerBreakdown b = m_structures.workerBreakdown((uint8)m_team);
            const auto pair = [&](const char* name, int first, int second, const glm::vec3& color)
            {
                snprintf(text, sizeof(text), "%d / %d", first, second);
                hud.setCounterText(name, text, color);
            };
            pair("Workers|Harvest / production", b.harvest, b.production, plain);
            pair("Workers|Carrying / building", b.carrying, b.building, plain);
            pair("Workers|Guards / gun crews", b.guards, b.crews, b.guards + b.crews > 0 ? glm::vec3(1.0f, 0.6f, 0.4f) : plain);
            pair("Workers|Waiting / at home", b.waiting, b.home, plain);
        }
    }
    {
        // The team's stocks, summed from the stores. Munitions include those in the guns.
        float wood = 0.0f, ammo = 0.0f, ammoInGuns = 0.0f;
        for (const StructureSystem::Ref& s : m_structures.structures())
        {
            if (s.state->team != (uint32)m_team || s.state->blueprint)
                continue;
            if (s.type == EStructureType::MineralSilo || s.type == EStructureType::FuelTank)
                wood += s.state->store[1];
            (isGunType(s.type) ? ammoInGuns : ammo) += s.state->store[GoodMunitions];
        }
        hud.setCounter("Stores|Stone", m_structures.minerals((uint8)m_team), 0, glm::vec3(0.7f, 0.68f, 0.64f));
        hud.setCounter("Stores|Wood", wood, 0, glm::vec3(1.0f, 0.6f, 0.2f));
        hud.setCounter("Stores|Food", m_structures.food((uint8)m_team), 0, glm::vec3(0.95f, 0.8f, 0.3f));
        char text[48];
        snprintf(text, sizeof(text), "%.0f + %.0f in guns", ammo, ammoInGuns);
        hud.setCounterText("Stores|Munitions", text, glm::vec3(0.55f, 0.9f, 1.0f));
    }
    if (m_sandboxWorld) // the players place the Base: say so until one stands
    {
        glm::vec3 base(0.0f);
        if (m_structures.teamBase((uint8)m_team, base))
            hud.removeCounter("Hint|Beacon");
        else
            hud.setCounterText("Hint|Beacon", "not placed - Tab, then click the ground (free)", glm::vec3(1.0f, 0.85f, 0.4f));
    }
    if (m_coop && !m_isClient && m_settings.coopEnemies) // the wave clock is authority state (clients get the GWv log)
    {
        // The match clock as h:mm:ss (sim time since the world spawned; saved and restored).
        const int total = (int)m_matchTime;
        char clock[16];
        snprintf(clock, sizeof(clock), "%d:%02d:%02d", total / 3600, (total / 60) % 60, total % 60);
        hud.setCounterText("World|Time", clock, glm::vec3(0.9f, 0.9f, 0.9f));
        const float hours = Globals::settings.sky.timeOfDay;
        char sun[32];
        snprintf(sun, sizeof(sun), "%s %d  %02d:%02d", m_night ? "Night" : "Day", m_night ? m_nightIndex : m_nightIndex + 1,
            (int)hours % 24, (int)(hours * 60.0f) % 60);
        hud.setCounterText("World|Sun", sun, m_night ? glm::vec3(0.6f, 0.5f, 1.0f) : glm::vec3(1.0f, 0.85f, 0.4f));
        // Live AI bodies against "Max enemy units" - an O(1) roster size, so no caching.
        hud.setCounter("Enemy|Alive", (float)aiAliveCount(), 0, glm::vec3(1.0f, 0.45f, 0.3f));
        hud.setCounter("Enemy|Next wave power", nextWaveBudget(), 0, glm::vec3(1.0f, 0.45f, 0.3f)); // budget points before the alive cap
        if (m_night)
            hud.setCounter("Enemy|Next wave in (s)", glm::max(m_waveTimer, 0.0f), 0, glm::vec3(1.0f, 0.45f, 0.3f));
        else
            hud.removeCounter("Enemy|Next wave in (s)");
    }
}

void GameMatch::updateGameInput(const Camera& camera)
{
    // Grid keys first, then the active mode consumes the clicks. Requests queue here and are applied in the
    // authority tick. Unconsumed RMB becomes a move order. The hotbar eats clicks over it.
    ProfileScope modeScope("Game mode input", EProfileCategory::Game);
    updateModeSwitching();
    if (m_fTapPending)
    {
        m_fTapPending = false;
        if (m_sandboxWorld && !m_isClient) // the flag and the ship are the authority's
            onFTap(camera);
    }
    if (m_rallyActive) // the flag on the ground: a gold ring, and the HUD says how to clear it
    {
        drawCircle(m_rallyPos + glm::vec3(0.0f, 0.2f, 0.0f), 1.5f, packColor(glm::vec3(1.0f, 0.85f, 0.35f)), 24);
        Globals::gameHud.setCounterText("Hint|Flag", "hold F: clear", glm::vec3(1.0f, 0.85f, 0.35f));
    }
    else
        Globals::gameHud.removeCounter("Hint|Flag");
    m_frameBuildReason = "";
    m_frameBuildNote.clear();
    m_rmbConsumed = false;
    bool lmbEdge = m_placeClicked;
    bool rmbEdge = m_rmbClicked;
    m_placeClicked = false;
    m_rmbClicked = false;
    if (const int button = Globals::gameHud.popupButtonAtScreenPos(m_mousePos); button >= 0)
    {
        // Picker popups eat clicks the way the hotbar does.
        if (const int sel = m_selectedId != 0 ? m_structures.structureIndexById(m_selectedId) : -1; lmbEdge && sel >= 0)
        {
            if (button == upgradeButtonIndex(sel)) // the last button: the upgrade (or its cancel)
            {
                const uint32 id = m_selectedId;
                requestUpgrade(oc::span<const uint32>(&id, 1), m_structures.structureUpgrading(sel));
            }
            else if (hasStorePriority(m_structures.structureType(sel)))
                requestSetUnitType(m_selectedId, (uint8)glm::min(button, (int)EStorePriority::Count - 1));
            else
                requestSetUnitType(m_selectedId, c_barracksMenu[glm::min(button, (int)oc::size(c_barracksMenu) - 1)]);
        }
        lmbEdge = false;
        rmbEdge = false;
        m_rmbMoveDrag = false;
    }
    else if (const int slot = Globals::gameHud.slotAtScreenPos(m_mousePos); slot >= 0)
    {
        if (lmbEdge)
            activateSlot(slot);
        lmbEdge = false;
        rmbEdge = false;
        m_rmbMoveDrag = false; // dragging a move order onto the hotbar ends it
    }
    else if (const int tab = Globals::gameHud.tabAtScreenPos(m_mousePos); tab >= 0)
    {
        if (lmbEdge)
            activateTab(tab);
        lmbEdge = false;
        rmbEdge = false;
        m_rmbMoveDrag = false;
    }
    // A right click closes the build UI at once. The page keeps its last item.
    if (m_sandboxWorld && m_buildUi && rmbEdge)
    {
        setMode(EPlayerMode::Select);
        m_buildUi = false;
        rmbEdge = false;
    }
    const bool confirmEdge = lmbEdge;
    if (m_landPlacing) // the ship's landing ghost takes the clicks (no beam, no build, no move order)
    {
        m_beamHeld = false;
        updateLandPlacement(camera, confirmEdge, rmbEdge);
        return;
    }
    // Staff beam: LMB held in PLAY shines along the crosshair; the press still picks what is under it.
    m_beamHeld = m_sandboxWorld && !m_buildUi && m_mode == EPlayerMode::Select && m_lmbDown && m_player.entity();
    if (m_beamHeld)
        m_beamDir = glm::normalize(glm::vec3(glm::inverse(camera.viewMatrix) * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f)));
    refreshBuildHotbar();

    switch (m_mode)
    {
    case EPlayerMode::Build:  updateBuildMode(camera, confirmEdge, rmbEdge); break;
    case EPlayerMode::Delete: updateDeleteMode(camera, confirmEdge); break;
    case EPlayerMode::Upgrade: updateUpgradeMode(camera, confirmEdge); break;
    case EPlayerMode::Select: updateSelectMode(camera, confirmEdge, rmbEdge); break;
    }
    m_lmbReleased = false;
    showBuildReason(m_frameBuildReason);
    showBuildNote();
    updateShipHud();

    // RMB always moves the player; CTRL on the press orders the selected units only.
    if (!m_rmbDown)
        m_rmbMoveDrag = false;
    if (rmbEdge) // the sandbox world's player walks with WASD: RMB orders only the selected units
        m_rmbUnitsOnly = m_sandboxWorld || (SDL_GetModState() & SDL_KMOD_CTRL) != 0;
    if (rmbEdge && !m_rmbConsumed)
    {
        // Walk-through pieces take a plain ground order.
        int hover = hoveredStructure(camera);
        if (hover >= 0 && isWalkThrough(m_structures.structureType(hover)))
            hover = -1;
        glm::vec3 clicked;
        if (hover >= 0 && aimGroundPoint(camera, clicked))
        {
            moveOrderAt(pointOutsideFootprint(clicked, hover), /*includePlayer*/ !m_rmbUnitsOnly);
            m_rmbMoveDrag = false; // a building order is one-shot: dragging off it must not re-aim
        }
        else if (hover < 0)
            m_rmbMoveDrag = true; // ground: holding keeps re-aiming at the cursor
    }
    glm::vec3 moveGround;
    if (m_rmbMoveDrag && aimGroundPoint(camera, moveGround))
    {
        const glm::vec3 dest = clampToOpenGround(glm::vec3(moveGround.x, 0.0f, moveGround.z));
        if (!m_rmbUnitsOnly)
            m_player.setMoveTarget(dest);
        orderSelectedUnits(dest, rmbEdge);
    }
    if (m_player.hasMoveTarget()) // destination marker until the capsule arrives
        drawCircle(m_player.moveTarget() + glm::vec3(0.0f, 0.15f, 0.0f), 0.6f,
            packColor(glm::vec3(0.3f, 0.95f, 0.6f)), 16);

    const float shieldR = m_player.shieldRadius();
    if (shieldR > 0.05f)
        drawCircle(m_player.interpolatedPos(), shieldR, packColor(glm::vec3(0.3f, 0.8f, 1.0f)), 32);
}

void GameMatch::updateWindowed(Camera& camera, float deltaSec)
{
    if (!m_enabled)
        return;
    ProfileScope scope("Game windowed", EProfileCategory::Game);

    // Detached camera: the fly camera is running, so the follow camera and game input stand down. F3 toggles it.
    const bool flyKeyDown = Globals::input.isWindowHasFocus() && Globals::ui.isViewportFocused()
        && Globals::input.isKeyDown(SDL_Scancode::SDL_SCANCODE_F3);
    if (flyKeyDown && !m_flyKeyWasDown)
    {
        GamePlayerSettings& player = Globals::settings.game.player;
        player.detachCamera = !player.detachCamera;
        if (player.detachCamera)
            player.detachFocus = true;
    }
    m_flyKeyWasDown = flyKeyDown;
    const bool detached = m_player.cameraDetached();
    if (m_sandboxWorld)
    {
        // Crosshair aim, except in the build UI where the cursor is free.
        if (!m_buildUi)
        {
            const Rect viewport = Globals::ui.getViewportRect();
            m_mousePos = glm::vec2((float)(viewport.min.x + viewport.max.x), (float)(viewport.min.y + viewport.max.y)) * 0.5f;
        }
        if (m_crosshairShown != !m_buildUi)
        {
            m_crosshairShown = !m_buildUi;
            Globals::gameHud.setCrosshair(m_crosshairShown);
        }
        if (!detached)
        {
            const PhysicsComponent* pc = m_player.entity() ? getComponent<PhysicsComponent>(m_player.entity()) : nullptr;
            const bool helm = m_piloting && m_ship.exists();
            m_camera.applyThirdPerson(camera, helm ? m_ship.toWorld(glm::vec3(0.0f, 6.0f, 4.0f)) : m_player.interpolatedPos(),
                m_lookDelta, m_wheelAccum, pc && pc->body.isValid() ? &pc->body : nullptr,
                helm ? Globals::settings.game.ship.cameraDistance : 0.0f);
        }
        m_lookDelta = glm::vec2(0.0f);
    }
    else if (!detached)
    {
        Input& input = Globals::input;
        // Arrow keys yaw the camera (Q/E are grid hotkeys).
        const float yawAxis = (input.isKeyDown(SDL_Scancode::SDL_SCANCODE_RIGHT) ? 1.0f : 0.0f)
                            - (input.isKeyDown(SDL_Scancode::SDL_SCANCODE_LEFT) ? 1.0f : 0.0f);
        m_camera.apply(camera, m_player.interpolatedPos(), deltaSec, yawAxis, m_dragDeltaX, m_wheelAccum);
    }
    m_dragDeltaX = 0.0f;
    m_wheelAccum = 0.0f;
    // Scene focus is the player: the sun cascades, RTAO and GI centre on it. Detaching keeps it there unless "Detach focus point" is on.
    if (detached && m_player.focusDetached())
        Globals::rendererVK.clearSceneFocus();
    else
    {
        // Player X/Z only, Y pinned to the ground: a jump must not slide the cascades.
        const glm::vec3 playerPos = m_player.interpolatedPos();
        Globals::rendererVK.setSceneFocus(glm::vec3(playerPos.x, groundY(playerPos.x, playerPos.z, playerPos.y - 0.8f) + 1.0f, playerPos.z));
    }
    if (detached)
    {
        m_placeClicked = false;
        m_rmbClicked = false;
        m_lmbReleased = false;
        m_rmbMoveDrag = false;
        refreshBuildHotbar(); // the HUD stays live
    }
    else
        updateGameInput(camera);

    m_structures.drawDebug(m_mode == EPlayerMode::Build || m_buildUi, armedType(), m_selectedId);
    m_npcs.drawBeams(deltaSec); // ages the strikes, draws the melee hit lines (the turret's light: drawBeamLights, in update)
    {
        // Sound: what was posted since the last frame, heard from the player (or the camera when detached).
        GameSound::Frame sound;
        sound.camera = &camera;
        sound.ear = detached ? camera.position : m_player.interpolatedPos();
        sound.daylight = daylight();
        sound.outdoors = m_sandboxWorld;
        sound.localTeam = (int)m_team;
        sound.playerHealth = m_player.entity() ? m_player.health() : -1.0f;
        m_sound.update(sound, m_structures);
    }
    if (Globals::navSystem.debugMode() > 0)
    {
        ProfileScope navDrawScope("Nav debug draw", EProfileCategory::Game);
        // Nav draws on y = 0: each line end is lifted to the ground (probes cached per metre square).
        oc::unordered_map<uint64, float> ground;
        const auto lift = [&](const glm::vec3& p)
        {
            const int qx = (int)std::floor(p.x), qz = (int)std::floor(p.z);
            const uint64 key = ((uint64)(uint32)qx << 32) | (uint32)qz;
            auto it = ground.find(key);
            if (it == ground.end())
                it = ground.emplace(key, groundY((float)qx + 0.5f, (float)qz + 0.5f, m_basePos.y)).first;
            return p + glm::vec3(0.0f, it->second, 0.0f);
        };
        Globals::navSystem.drawDebug(m_player.interpolatedPos(),
            [&](const glm::vec3& a, const glm::vec3& b, uint32 color) { Globals::rendererVK.addDebugLine(lift(a), lift(b), color); });
    }

    // Barracks routes (own team): bright for the selected barracks, dim otherwise.
    ProfileScope routesScope("Barracks routes", EProfileCategory::Game);
    for (int i = 0; i < m_structures.structureCount(); ++i)
    {
        const oc::span<const glm::vec3> route = m_structures.structureRoute(i);
        if (route.empty() || m_structures.structureTeam(i) != (uint8)m_team)
            continue;
        const bool bright = m_structures.structureId(i) == m_selectedId;
        const uint32 routeColor = packColor(glm::vec3(0.3f, 0.95f, 0.6f) * (bright ? 1.0f : 0.4f));
        glm::vec3 prev = m_structures.structureGroundPos(i) + glm::vec3(0.0f, 0.4f, 0.0f);
        for (const glm::vec3& wp : route)
        {
            const glm::vec3 p(wp.x, groundY(wp.x, wp.z, prev.y - 0.4f) + 0.4f, wp.z);
            Globals::rendererVK.addDebugLine(prev, p, routeColor);
            drawCircle(p, m_structures.waypointRadius(), routeColor, 24);
            prev = p;
        }
    }
    // House links (own team), bright while an end is selected, dim while a barracks or house is armed.
    const int sel = m_structures.structureIndexById(m_selectedId);
    const EStructureType selType = sel >= 0 ? m_structures.structureType(sel) : EStructureType::Count;
    if (selType == EStructureType::Constructor)
        drawCircle(m_structures.structureGroundPos(sel) + glm::vec3(0.0f, 0.4f, 0.0f),
            m_structures.constructorRange(), packColor(glm::vec3(0.9f, 0.7f, 0.3f)), 40);
    const EStructureType armed = armedType();
    const bool allLinks = armed == EStructureType::Barracks || armed == EStructureType::House;
    const bool anyLinks = allLinks || selType == EStructureType::Barracks || selType == EStructureType::House;
    for (int i = 0; anyLinks && i < m_structures.structureCount(); ++i)
    {
        if (m_structures.structureType(i) != EStructureType::House
            || m_structures.structureTeam(i) != (uint8)m_team)
            continue;
        const bool houseSelected = m_structures.structureId(i) == m_selectedId;
        const glm::vec3 housePos = m_structures.structureGroundPos(i) + glm::vec3(0.0f, 0.4f, 0.0f);
        if (houseSelected)
            drawCircle(housePos, m_structures.houseLinkRadius(), packColor(glm::vec3(0.9f, 0.7f, 0.3f)), 48);
        const uint32 linked = m_structures.structureLinkedId(i);
        const int barracks = linked != 0 ? m_structures.structureIndexById(linked) : -1;
        if (barracks < 0)
            continue;
        const bool bright = houseSelected || linked == m_selectedId;
        if (!bright && !allLinks)
            continue;
        Globals::rendererVK.addDebugLine(housePos,
            m_structures.structureGroundPos(barracks) + glm::vec3(0.0f, 0.4f, 0.0f),
            packColor(glm::vec3(0.9f, 0.7f, 0.3f) * (bright ? 1.0f : 0.4f)));
    }

    routesScope.stop();

    // The labels job (submitWorldLabels) reads this frame's camera and viewport captured here.
    m_labelsCamera = camera;
    {
        const int hover = hoveredStructure(camera);
        m_labelsHoverId = hover >= 0 ? m_structures.structureId(hover) : 0;
    }
    m_labelsViewport = Globals::ui.getViewportRect();
    m_labelsCameraValid = true;
    {
        ProfileScope hudScope("Game HUD update", EProfileCategory::Game);
        updateHud();
    }
}
