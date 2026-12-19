module Game;

import Core;
import Core.glm;
import Core.Log;
import Entity;
import Nav;
import File; // AssetNode + loadAssetFile/writeAssetText (game save/load)
import :Match;
import :Player;
import :Structures;
import :Npc;
import :Sound;

// Save and load (F9 / F10, authority only) and the profiling scenario built on the load. See SaveLoad.md.

static constexpr const char* c_gameSavePath = "Local/gamesave.txt"; // cwd = Assets/

void GameMatch::saveGame()
{
    if (m_isClient)
    {
        Log::warning("Save game: server only");
        return;
    }
    AssetNode root; // unnamed - writeAssetText writes only the children
    if (m_coop)
    {
        root.set("WaveIndex", oc::to_string(m_waveIndex));
        root.set("WaveTimer", glm::max(m_waveTimer, 0.0f));
        root.set("NightIndex", oc::to_string(m_nightIndex));
        root.set("Night", m_night);
        root.set("TimeOfDay", Globals::settings.sky.timeOfDay);
        root.set("NightWave", oc::to_string(m_nightWave));
        root.set("WaveScale", m_waveScale);
        root.set("MatchTime", m_matchTime);
        saveTrickle(root);
    }
    else if (m_coopMap.built && m_coopMap.pvp)
        root.set("PvpMap", oc::to_string((int)m_coopMap.pvpMap));
    // The local player only. A load without the key leaves the player put.
    if (m_player.entity())
        root.set("PlayerPos", m_player.bodyPos());
    if (m_rallyActive)
        root.set("RallyPos", m_rallyPos);
    if (m_ship.exists())
    {
        root.set("ShipType", oc::to_string((int)m_ship.type()));
        root.set("ShipPos", m_ship.grounded() ? m_ship.landedPos() : m_ship.position());
        root.set("ShipYaw", m_ship.yaw());
        if (m_ship.grounded())
        {
            root.set("ShipLanded", true);
            root.set("ShipTurns", oc::to_string(m_ship.quarterTurns()));
        }
        if (m_hasShipHome)
        {
            root.set("ShipHome", m_shipHome);
            root.set("ShipHomeTurns", oc::to_string(m_shipHomeTurns));
        }
    }
    m_structures.saveTo(root);
    m_npcs.saveUnits(root);
    if (!FileSystem::writeFileStr(c_gameSavePath, writeAssetText(root), /*allowMainThread*/ true))
    {
        Log::warning(oc::string("Save game: cannot write ") + c_gameSavePath);
        return;
    }
    Log::info(oc::string("Game saved to ") + c_gameSavePath);
}

void GameMatch::loadGame(oc::string_view path)
{
    if (m_isClient)
    {
        Log::warning("Load game: server only");
        return;
    }
    AssetNode root;
    oc::string error;
    if (!loadAssetFile(path.empty() ? oc::string(c_gameSavePath) : oc::string(path), root, error))
    {
        Log::warning("Load game: " + error);
        return;
    }
    // A PvP save names its arena: build it first. Clients rebuild from GMp.
    if (const AssetNode* mapNode = root.find("PvpMap"); mapNode && !m_coop)
    {
        const EPvpMap map = (EPvpMap)glm::clamp(mapNode->asInt(), 0, (int)EPvpMap::Count - 1);
        if (!m_coopMap.built || !m_coopMap.pvp || m_coopMap.pvpMap != map)
        {
            m_structures.clearAllStructures();
            rebuildPvpMap(map);
            if (m_isServer)
                sendMapSeed();
        }
    }
    // The ship first: its deck's structures load in ship space.
    if (const AssetNode* n = root.find("ShipPos"); n && m_ship.exists())
    {
        m_piloting = m_helmSeated = false;
        m_player.clearSeat();
        // A save of another ship type: that ship (the deck's structures below are on its tiles). No key: the ship as it is.
        if (const AssetNode* t = root.find("ShipType"); t && (EShipType)t->asInt() != m_ship.type())
            spawnShip((EShipType)glm::clamp(t->asInt(), 0, (int)EShipType::Count - 1), m_ship.position(), m_ship.yaw());
        m_structures.setShipPose(true, m_ship.position(), m_ship.rotation(), false);
        m_structures.tickShipStructures();
        const glm::vec3 shipPos = n->asVec3(m_ship.position());
        if (root.find("ShipLanded") && root.find("ShipLanded")->asBool())
            m_ship.landAt(shipPos, root.find("ShipTurns") ? root.find("ShipTurns")->asInt() : 0);
        else
            m_ship.teleport(shipPos, root.find("ShipYaw") ? root.find("ShipYaw")->asFloat() : m_ship.yaw());
        m_structures.setShipPose(true, m_ship.position(), m_ship.rotation(), m_ship.landed());
        m_structures.tickShipStructures();
        m_landPlacing = false;
        m_hasShipHome = root.find("ShipHome") != nullptr;
        if (m_hasShipHome)
        {
            m_shipHome = root.find("ShipHome")->asVec3();
            m_shipHomeTurns = root.find("ShipHomeTurns") ? (root.find("ShipHomeTurns")->asInt() & 3) : 0;
        }
    }
    m_structures.loadFrom(root);
    m_structures.ensureShipRails();
    m_npcs.loadUnits(root, m_structures);
    GameSound::discardPosted();
    m_selectedId = 0;
    if (const AssetNode* n = root.find("WaveIndex"))
        m_waveIndex = glm::max(n->asInt(), 0);
    if (const AssetNode* n = root.find("WaveTimer"))
        m_waveTimer = glm::max(n->asFloat(), 0.0f);
    if (m_coop)
    {
        if (const AssetNode* n = root.find("NightIndex"))
            m_nightIndex = glm::max(n->asInt(), 0);
        if (const AssetNode* n = root.find("Night"))
            m_night = n->asBool();
        if (const AssetNode* n = root.find("TimeOfDay"))
            Globals::settings.sky.timeOfDay = glm::clamp(n->asFloat(), 0.0f, 23.99f);
        m_weatherNight = -1;
        if (const AssetNode* n = root.find("NightWave"))
            m_nightWave = glm::max(n->asInt(), 0);
        if (const AssetNode* n = root.find("WaveScale"))
            m_waveScale = glm::max(n->asFloat(), 0.0f);
        m_faction.clear();
        m_factionSettleIn = 0.5f;
    }
    if (const AssetNode* n = root.find("MatchTime"))
        m_matchTime = glm::max(n->asFloat(), 0.0f);
    // The local player is restored pre-physics on the main thread; older saves leave it put.
    if (const AssetNode* n = root.find("RallyPos"))
        setRally(true, n->asVec3());
    else
        setRally(false, glm::vec3(0.0f));
    if (const AssetNode* n = root.find("PlayerPos"))
        m_player.teleport(n->asVec3(m_player.bodyPos()));
    loadTrickle(root);
    if (m_isServer)
    {
        for (int i = 0; i < m_structures.structureCount(); ++i)
        {
            if (m_structures.structureOnShip(i))
                continue;
            sendStructurePlaced(i);
            if (!m_structures.structureRoute(i).empty())
                sendRoute(i);
            if (hasOrderByte(m_structures.structureType(i)))
                sendUnitType(i);
        }
        sendAllAreas();
    }
}

// ---- the profiling scenario ----

bool GameMatch::runScenario(oc::string_view savePath)
{
    if (!m_enabled || m_isClient)
    {
        Log::warning("Scenario: needs --game on the authority (single player or server)");
        return false;
    }
    // The sandbox world's load waits for the Base site (tickBaseSite runs it).
    if (m_sandboxWorld && !m_siteFound)
    {
        m_scenarioWaitsForSite = true;
        m_scenarioSave = oc::string(savePath);
        Log::info("Scenario: waits for the Base site");
        return true;
    }
    {
        const FileSystem::AllowMainThreadIO scenarioIo;
        loadGame(savePath);
    }
    Log::info(oc::format("Scenario: loaded '{}'", savePath.empty() ? oc::string_view(c_gameSavePath) : savePath));
    // PvP: march every unit on the other Base. Co-op: no order, the session runs as saved.
    m_scenarioOrderPending = !m_coop;
    m_scenarioOrderTries = 0;
    return true;
}

void GameMatch::issueScenarioOrder()
{
    m_selectedUnits.clear();
    oc::vector<Entity*> units;
    NpcSystem::queryAllUnits(units); // puppets already excluded
    for (Entity* e : units)
        if (const GameUnitComponent* u = getComponent<GameUnitComponent>(e); u->alive() && u->team == (uint32)m_team)
            m_selectedUnits.push_back(EntityPtr(e));
    // The enemy Base view refreshes a frame after the units, so wait for it too.
    int enemyBase = -1;
    for (int i = 0; i < m_structures.structureCount() && enemyBase < 0; ++i)
        if (m_structures.structureType(i) == EStructureType::Base && m_structures.structureTeam(i) != (uint8)m_team)
            enemyBase = i;
    // Also wait for the published Nav raster: an order before it walks into the walls.
    const bool ready = !m_selectedUnits.empty() && enemyBase >= 0 && Globals::navSystem.raster() != nullptr;
    if (!ready && ++m_scenarioOrderTries < 600)
        return;
    if (!ready)
        Log::warning(oc::format("Scenario: giving up after {} frames ({} units, enemy Base {}, raster {})", m_scenarioOrderTries,
            (uint32)m_selectedUnits.size(), enemyBase >= 0 ? "found" : "missing", Globals::navSystem.raster() != nullptr ? "published" : "missing"));
    m_scenarioOrderPending = false;
    const glm::vec3 target = enemyBase >= 0 ? pointOutsideFootprint(m_structures.structurePos(enemyBase), enemyBase)
                                            : (m_team == 0 ? m_enemyBasePos : m_basePos);
    const bool laneSeeded = moveOrderAt(target);
    Log::info(oc::format("Scenario: {} units ordered to ({:.0f}, {:.0f}) after {} frames, lane {}", (uint32)m_selectedUnits.size(),
        m_player.moveTarget().x, m_player.moveTarget().z, m_scenarioOrderTries, laneSeeded ? "plan queued" : "NOT queued (no raster yet)"));
}
