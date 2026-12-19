module Game;

import Core;
import Core.glm;
import Core.Transform;
import Core.SDL;
import Core.Log;
import Core.Time; // the hover cards' real-clock cadence
import Core.Camera;
import Core.Rect;
import Core.GameHud;
import Input;
import UI;
import Entity;
import RendererVK;
import Nav;
import Physics; // the sandbox world's terrain aim ray
import :Match;
import :Player;
import :Structures;
import :Npc;

// Interaction: hotbar, modes, placement, selection and RMB orders. Runs in updateWindowed. See Hotbar.md.

// Grid hotkeys: 12 slots on QWER / ASDF / ZXCV, row-major.
static constexpr int c_gridSlots = 12;
static constexpr SDL_Scancode c_gridKeys[c_gridSlots] = {
    SDL_Scancode::SDL_SCANCODE_Q, SDL_Scancode::SDL_SCANCODE_W, SDL_Scancode::SDL_SCANCODE_E, SDL_Scancode::SDL_SCANCODE_R,
    SDL_Scancode::SDL_SCANCODE_A, SDL_Scancode::SDL_SCANCODE_S, SDL_Scancode::SDL_SCANCODE_D, SDL_Scancode::SDL_SCANCODE_F,
    SDL_Scancode::SDL_SCANCODE_Z, SDL_Scancode::SDL_SCANCODE_X, SDL_Scancode::SDL_SCANCODE_C, SDL_Scancode::SDL_SCANCODE_V,
};
static_assert(oc::size(c_gridKeyLabels) == c_gridSlots);
static constexpr SDL_Scancode c_gridNumberKeys[c_gridSlots] = {
    SDL_Scancode::SDL_SCANCODE_1, SDL_Scancode::SDL_SCANCODE_2, SDL_Scancode::SDL_SCANCODE_3, SDL_Scancode::SDL_SCANCODE_4,
    SDL_Scancode::SDL_SCANCODE_5, SDL_Scancode::SDL_SCANCODE_6, SDL_Scancode::SDL_SCANCODE_7, SDL_Scancode::SDL_SCANCODE_8,
    SDL_Scancode::SDL_SCANCODE_9, SDL_Scancode::SDL_SCANCODE_0, SDL_Scancode::SDL_SCANCODE_MINUS, SDL_Scancode::SDL_SCANCODE_EQUALS,
};
static_assert(oc::size(c_gridNumberKeyLabels) == c_gridSlots);
// Build pages: each is a list of placeable types.
static constexpr int c_rootDeleteSlot = 9;
static constexpr int c_cancelSlot = 10;
static constexpr int c_numCategories = 6;
static_assert(c_numCategories == c_buildBarTabs && c_numCategories <= c_rootDeleteSlot);
static constexpr const char* c_buildCategories[c_numCategories] = { "EMPL", "UNIT", "STRC", "PROD", "RSRC", "AREA" }; // slot captions
static constexpr const char* c_buildCategoryNames[c_numCategories] = { "Emplacement", "Unit", "Structure", "Production", "Resource", "Areas" };
static constexpr const char* c_buildCategoryCards[c_numCategories] = { // the slots' and the tabs' hover cards
    "Emplacement\nThe lantern fields, the light towers, the cannon, the ballista and the builder's hut: what holds the demons off.",
    "Unit\nThe barracks, the armory, the mage tower, the watch post and the healer's hut.",
    "Structure\nRoads for the carriers (hold and drag to paint; over water a road becomes a bridge), walkways, walls, gates and the wards that make walls stronger.",
    "Production\nMaking stone, wood, food, light and munitions. The quarry, the lumberyard and the farm work the tiles of their area.",
    "Resource\nThe Beacon (the heart of the base: you build only inside its circle), houses for the workers, the storehouse for goods, the crystal store and the lens for light, the ammo store for munitions.",
    "Areas\nWhere the workers gather: fields for the farms, mines for the quarries, timber for the lumberyards. Hold and drag a box to paint its tiles; hold Shift and drag to erase. Free, never attacked, and a building placed on a tile replaces it." };
static constexpr EStructureType c_emplacementItems[] = {
    EStructureType::Emitter,     // LNTN
    EStructureType::Bastion,     // GLNT
    EStructureType::Turret,      // TOWR
    EStructureType::Searchlight, // SRCH
    EStructureType::Cannon,      // CANN: R turns it
    EStructureType::Ballista,    // BLST: R turns it
    EStructureType::Constructor, // BUIL
};
static constexpr EStructureType c_unitItems[] = {
    EStructureType::Barracks,     // BRK
    EStructureType::Armory,       // ARMR
    EStructureType::MageTower,    // MAGE
    EStructureType::WatchPost,    // WTCH: a tower for the guards and mages to stand on
    EStructureType::MedicStation, // HEAL
};
// The road paints (press and drag). Its bridge and crossings are placed by the stroke. Power cable and pipeline are off the bar.
static constexpr EStructureType c_structureItems[] = {
    EStructureType::CableConveyor, // ROAD
    EStructureType::Walkway,       // WALK: a road piece on a scaffold, to stand behind a wall and see over it
    EStructureType::Wall,          // WALL
    EStructureType::Gate,          // GATE
    EStructureType::WardResist,    // WRES: against a wall, a barrier that takes a share off every hit
    EStructureType::WardAbsorb,    // WABS: against a wall, a shield on each segment
    EStructureType::WardRetaliate, // WRET: against a wall, spikes that send a share of each bite back
};
static constexpr EStructureType c_productionItems[] = {
    EStructureType::Quarry,     // QRRY
    EStructureType::Lumberyard, // LMBR
    EStructureType::Farm,       // FARM
    EStructureType::Fabricator, // STNW
    EStructureType::Generator,  // HRTH
    EStructureType::Solar,      // MIRR
    EStructureType::AmmoWorks,  // AMMO: munitions from stone + light
};
// The Beacon is the only item until it stands (beaconFirst).
static constexpr EStructureType c_beaconItems[] = {
    EStructureType::Base, // BEACN: one per team, free, built at once
};
static constexpr EStructureType c_resourceItems[] = {
    EStructureType::House,       // HOUS
    EStructureType::MineralSilo, // STOR: the Storehouse, stone AND wood (the Fuel tank is off the hotbar)
    EStructureType::Battery,     // CRYS
    EStructureType::Lens,        // LENS
    EStructureType::AmmoStore,   // AMST
};
// Areas are painted tiles, not structures (see Areas.md).
static constexpr EStructureType c_areaItems[] = {
    EStructureType::AreaField,  // FIELD: for the Farms
    EStructureType::AreaMine,   // MINE: for the Quarries
    EStructureType::AreaTimber, // TMBR: for the Lumberyards
};
static constexpr float c_wallSegmentSpacing = 2.0f; // one segment per box width along the line
static constexpr int c_wallMaxSegments = 16;
static constexpr int c_cableMaxSegments = 32; // one paint-fill placement burst cap
static oc::span<const EStructureType> buildCategoryItems(bool beaconFirst, int category)
{
    if (beaconFirst)
        return c_beaconItems; // every page: the Beacon alone, until it stands
    switch (category)
    {
    case 0: return c_emplacementItems;
    case 1: return c_unitItems;
    case 2: return c_structureItems;
    case 3: return c_productionItems;
    case 4: return c_resourceItems;
    case 5: return c_areaItems;
    default: return {};
    }
}

// ---- the structure ghost ----

static void drawStructureGhostExtent(EStructureType type, const glm::vec3& groundPos, uint32 color,
    const glm::ivec2& ext)
{
    const glm::vec2 half(ext.x * StructureSystem::GridCellSize * 0.5f,
                         ext.y * StructureSystem::GridCellSize * 0.5f);
    const float height = StructureSystem::spawnHeightOf(type) * 2.0f;
    const glm::vec3 c = groundPos; // y = the height it will stand on (0 on the flat maps)
    const glm::vec3 corner[4] = {
        c + glm::vec3(-half.x, 0.0f, -half.y), c + glm::vec3(half.x, 0.0f, -half.y),
        c + glm::vec3(half.x, 0.0f, half.y),   c + glm::vec3(-half.x, 0.0f, half.y) };
    const glm::vec3 up(0.0f, height, 0.0f);
    for (int i = 0; i < 4; ++i)
    {
        const glm::vec3& a = corner[i];
        const glm::vec3& b = corner[(i + 1) % 4];
        Globals::rendererVK.addDebugLine(a, b, color);                 // base
        Globals::rendererVK.addDebugLine(a + up, b + up, color);       // top
        Globals::rendererVK.addDebugLine(a, a + up, color);            // riser
    }
    for (int i = 1; i < ext.x; ++i) // interior grid: which cells are taken
    {
        const float o = -half.x + i * StructureSystem::GridCellSize;
        Globals::rendererVK.addDebugLine(c + glm::vec3(o, 0.0f, -half.y), c + glm::vec3(o, 0.0f, half.y), color);
    }
    for (int i = 1; i < ext.y; ++i)
    {
        const float o = -half.y + i * StructureSystem::GridCellSize;
        Globals::rendererVK.addDebugLine(c + glm::vec3(-half.x, 0.0f, o), c + glm::vec3(half.x, 0.0f, o), color);
    }
}

void drawStructureGhost(EStructureType type, const glm::vec3& groundPos, uint32 color)
{
    drawStructureGhostExtent(type, groundPos, color,
        glm::ivec2(StructureSystem::footprintCellsOf(type)));
}

// ---- aiming ----

GameMatch::Aim GameMatch::computeAim(const Camera& camera, EStructureType type) const
{
    Aim aim;
    aim.type = type;

    glm::vec3 pos;
    bool onDeck = false;
    if (!aimGroundPoint(camera, pos, &onDeck))
        return aim;

    const glm::vec3 playerPos = m_player.bodyPos();
    if (onDeck)
    {
        // On the ship's deck: the deck's own tiles in ship space.
        if (isCableOrCrossing(type))
            return aim;
        const glm::vec3 local = m_ship.toLocal(pos);
        aim.ship = true;
        aim.local = StructureSystem::snapToDeck(type, glm::vec3(local.x, 0.0f, local.z));
        aim.pos = m_ship.toWorld(aim.local);
        aim.valid = true;
        aim.ground = StructureSystem::EGroundFit::Ok;
        const float dist = glm::length(glm::vec2(aim.pos.x - playerPos.x, aim.pos.z - playerPos.z));
        aim.affordable = isShipPlaceableType(type) && !beaconFirst() && dist <= m_structures.placeRange() + 2.0f
            && m_structures.deckCellsFree(type, aim.local) && !StructureSystem::actorInFootprint(type, aim.pos);
        return aim;
    }

    // Clamp to build range and flatten to the ground. The Base has no range.
    glm::vec2 offset = glm::vec2(pos.x, pos.z) - glm::vec2(playerPos.x, playerPos.z);
    const float dist = glm::length(offset);
    if (dist > m_structures.placeRange() && type != EStructureType::Base)
        offset *= m_structures.placeRange() / dist;
    aim.pos = glm::vec3(playerPos.x + offset.x, 0.0f, playerPos.z + offset.y);

    aim.pos = StructureSystem::snapToGrid(aim.type, aim.pos); // grid-aligned
    aim.type = roadPieceAt(aim.type, aim.pos);                // a road over water: the bridge piece

    aim.valid = true;
    // A gun on a road piece or walkway deck stands on it.
    if (isGunType(aim.type) && m_structures.cannonStandY(aim.pos, aim.pos.y))
        aim.ground = StructureSystem::EGroundFit::Ok;
    else
        aim.ground = m_structures.groundFit(aim.type, aim.pos, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), aim.pos.y);
    if (aim.ground == StructureSystem::EGroundFit::NoGround)
    {
        aim.valid = false;
        return aim;
    }
    // Affordable means the footprint is clear and empty of actors, and the Base's land allows it.
    aim.base = m_structures.baseFit(aim.type, aim.pos, (uint8)m_team);
    aim.affordable = aim.ground == StructureSystem::EGroundFit::Ok && aim.base == StructureSystem::EBaseFit::Ok
        && m_structures.cellsFree(aim.type, aim.pos) && !StructureSystem::actorInFootprint(aim.type, aim.pos);
    return aim;
}

EStructureType GameMatch::roadPieceAt(EStructureType armed, const glm::vec3& snapped) const
{
    if (armed != EStructureType::CableConveyor)
        return armed;
    float y = 0.0f;
    return m_structures.groundFit(armed, snapped, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), y) == StructureSystem::EGroundFit::Water
        ? EStructureType::Bridge : armed;
}

bool GameMatch::fitGround(EStructureType type, glm::vec3& p, const glm::quat& rot) const
{
    float y = 0.0f;
    const bool ok = m_structures.groundFit(type, p, rot, y) == StructureSystem::EGroundFit::Ok;
    p.y = y;
    return ok;
}

bool GameMatch::aimGroundPoint(const Camera& camera, glm::vec3& outPos, bool* onDeck) const
{
    const Ray ray = camera.screenToRay(Globals::ui.getViewportRect(), m_mousePos);
    if (onDeck)
        *onDeck = false;
    if (m_sandboxWorld)
    {
        // Terrain collider and the ship's deck plane (when the ray meets the deck first).
        constexpr float c_aimReach = 250.0f;
        float deckT = FLT_MAX;
        glm::vec3 deckPoint(0.0f);
        if (m_ship.exists())
        {
            const glm::quat inv = glm::inverse(m_ship.rotation());
            const glm::vec3 o = m_ship.toLocal(ray.origin);
            const glm::vec3 d = inv * ray.dir;
            if (glm::abs(d.y) > 1e-4f)
            {
                const float t = -o.y / d.y;
                const glm::vec3 l = o + d * t;
                if (t > 0.0f && t < c_aimReach
                    && m_ship.layout().deckCell((int)std::floor(l.x / StructureSystem::GridCellSize), (int)std::floor(l.z / StructureSystem::GridCellSize)))
                {
                    deckT = t;
                    deckPoint = m_ship.toWorld(l);
                }
            }
        }
        const PhysicsWorld::RayHit hit = Globals::physics.castRayClosest(ray.origin, ray.dir * c_aimReach,
            PhysicsLayers::bit("Terrain"));
        const float dirLen = glm::max(glm::length(ray.dir), 1e-6f);
        if (deckT < FLT_MAX && (!hit.hit || deckT <= glm::length(hit.point - ray.origin) / dirLen + 0.05f))
        {
            outPos = deckPoint;
            if (onDeck)
                *onDeck = true;
            return true;
        }
        if (!hit.hit)
            return false;
        outPos = hit.point;
        return true;
    }
    // Analytic ray vs the y = 0 plane (a physics ray hit the tall border walls instead).
    if (ray.dir.y > -1e-4f)
        return false;
    outPos = ray.origin + ray.dir * (-ray.origin.y / ray.dir.y);
    return true;
}

int GameMatch::hoveredStructure(const Camera& camera) const
{
    glm::vec3 aimPos;
    if (!aimGroundPoint(camera, aimPos))
        return -1;
    return m_structures.findConnectableNear(aimPos, 4.0f);
}

bool GameMatch::beaconFirst() const
{
    glm::vec3 base;
    return m_sandboxWorld && !m_structures.teamBase((uint8)m_team, base);
}

EStructureType GameMatch::armedType() const
{
    if (m_mode != EPlayerMode::Build || m_buildCategory < 0 || m_buildSelection < 0)
        return EStructureType::Count;
    const oc::span<const EStructureType> items = buildCategoryItems(beaconFirst(), m_buildCategory);
    return m_buildSelection < (int)items.size() ? items[m_buildSelection] : EStructureType::Count;
}

// ---- the hotbar and the modes ----

// Root page (categories) or the picked category's items. Called every windowed frame.
bool GameMatch::isRootPage() const
{
    return m_mode != EPlayerMode::Build || m_buildCategory < 0;
}

void GameMatch::refreshBuildHotbar()
{
    GameHud& hud = Globals::gameHud;
    // Hover cards are rebuilt once per real second (their tweaks are live); the setters early-out when unchanged.
    const double now = Globals::time.getElapsedSec(); // real clock: the cards refresh while paused too
    if (now - m_typeCardTime >= 1.0)
    {
        m_typeCardTime = now;
        for (int t = 0; t < (int)EStructureType::Count; ++t)
            m_typeCards[t] = oc::string(structureTypeName((EStructureType)t)) + "\n"
                + m_structures.describeType((EStructureType)t);
    }
    if (m_sandboxWorld)
    {
        refreshBuildBar();
        return;
    }
    uint32 used = 0; // slots this page filled; everything else is cleared at the end
    const auto itemSlot = [&](int slot, EStructureType type)
    {
        hud.setSlot(slot, c_structureShortNames[(int)type],
            m_structures.affordableCount(type, (uint8)m_team));
        hud.setSlotTooltip(slot, m_typeCards[(int)type]);
        used |= 1u << slot;
    };
    const auto plainSlot = [&](int slot, const char* label, const char* card)
    {
        hud.setSlot(slot, label, 0);
        hud.setSlotTooltip(slot, card);
        used |= 1u << slot;
    };
    if (isRootPage())
    {
        for (int i = 0; i < c_numCategories; ++i)
            plainSlot(i, c_buildCategories[i], c_buildCategoryCards[i]);
        hud.selectSlot(m_mode == EPlayerMode::Delete ? c_rootDeleteSlot : -1);
    }
    else
    {
        const oc::span<const EStructureType> items = buildCategoryItems(beaconFirst(), m_buildCategory);
        for (int i = 0; i < (int)items.size() && i < c_rootDeleteSlot; ++i)
            itemSlot(i, items[i]);
        hud.selectSlot(m_buildSelection);
    }
    plainSlot(c_rootDeleteSlot, "DEL", "Delete\nClick a structure to demolish it."); // X on EVERY page
    plainSlot(c_cancelSlot, "CNCL", "Cancel\nBack to Select mode.");                 // C on EVERY page
    for (int i = 0; i < GameHud::NumSlots; ++i)
        if (!(used & (1u << i)))
            hud.clearSlot(i);
}

void GameMatch::setMode(EPlayerMode mode)
{
    if (m_mode == mode)
        return;
    m_mode = mode;
    m_boxSelectBlocked = m_lmbDown;
    m_selectedId = 0;
    m_wallPlacing = false;
    m_cablePainting = false;
    m_upgradeDragging = false;
    m_buildSelection = -1;
    if (mode != EPlayerMode::Build)
        m_buildCategory = -1; // back to the root page
    refreshBuildHotbar();
    switch (mode)
    {
    case EPlayerMode::Build:  break;
    case EPlayerMode::Upgrade: break;
    case EPlayerMode::Delete: Log::info("Delete mode (X): click a structure to demolish (one, then back to Select) - X cancels"); break;
    case EPlayerMode::Select: Log::info("Select mode: click inspects, RMB routes / moves - Q/W/E/R/A build pages, X delete"); break;
    }
}

// One level back: a half-finished step drops first, then the armed item, then the page.
void GameMatch::cancelOneLevel()
{
    if (m_mode == EPlayerMode::Build && m_buildSelection >= 0)
    {
        if (m_wallPlacing || m_cablePainting || m_areaDragging)
        {
            m_wallPlacing = false;
            m_cablePainting = false;
            m_areaDragging = false;
        }
        else
            disarmBuild();
    }
    else if (m_mode == EPlayerMode::Upgrade && m_upgradeDragging)
        m_upgradeDragging = false;
    else
        setMode(EPlayerMode::Select);
}

// A click on a page tab shows that page with nothing armed.
void GameMatch::activateTab(int page)
{
    if (!m_sandboxWorld || page < 0 || page >= c_buildBarTabs || m_mode == EPlayerMode::Upgrade) // (its one tab: nothing to switch)
        return;
    m_buildUi = true;
    setMode(EPlayerMode::Build);
    m_buildCategory = page;
    m_buildSelection = -1;
    m_wallPlacing = false;
    m_cablePainting = false;
    m_cablePendingValid = false;
    m_lastPage = page;
    refreshBuildHotbar();
}

// One entry point for a hotbar slot, by key or by click.
void GameMatch::activateSlot(int slot)
{
    if (slot < 0 || slot >= c_gridSlots)
        return;
    if (m_sandboxWorld)
    {
        m_buildUi = true;
        if (m_mode == EPlayerMode::Upgrade) // the upgrade mode's slots are its filters
        {
            if (slot < (int)EUpgradeFilter::Count)
                m_upgradeFilter = (EUpgradeFilter)slot;
            refreshBuildHotbar();
            return;
        }
        if (slot < (int)buildCategoryItems(beaconFirst(), buildBarPage()).size())
            armPageItem(buildBarPage(), slot);
        else
            refreshBuildHotbar(); // past the page's items: just the bar
        return;
    }
    if (isRootPage())
    {
        if (slot < c_numCategories)
        {
            setMode(EPlayerMode::Build);
            m_buildCategory = slot;
            m_buildSelection = -1;
            refreshBuildHotbar();
            Log::info(oc::string("Build: ") + c_buildCategoryNames[slot]
                + " - grid keys arm an item, LMB places, RMB cancels, C/Esc back");
        }
        else if (slot == c_rootDeleteSlot)
            setMode(m_mode == EPlayerMode::Delete ? EPlayerMode::Select : EPlayerMode::Delete);
        else if (slot == c_cancelSlot)
            setMode(EPlayerMode::Select);
        return;
    }
    // CATEGORY page
    if (slot == c_cancelSlot)
    {
        setMode(EPlayerMode::Select);
        return;
    }
    if (slot == c_rootDeleteSlot)
    {
        setMode(EPlayerMode::Delete);
        return;
    }
    if (slot >= (int)buildCategoryItems(beaconFirst(), m_buildCategory).size() || slot >= c_rootDeleteSlot)
        return; // empty slot
    m_wallPlacing = false; // switching items drops half-done flows
    m_cablePainting = false;
    m_cablePendingValid = false;
    m_buildSelection = slot;
    refreshBuildHotbar();
}

void GameMatch::armPageItem(int category, int selection)
{
    const int count = (int)buildCategoryItems(beaconFirst(), category).size();
    if (count <= 0)
        return;
    setMode(EPlayerMode::Build);
    m_buildCategory = category;
    m_wallPlacing = false; // switching items drops half-done flows
    m_cablePainting = false;
    m_cablePendingValid = false;
    m_buildSelection = glm::clamp(selection, 0, count - 1);
    m_pageSelection[category] = m_buildSelection;
    m_lastPage = category;
    refreshBuildHotbar();
}

void GameMatch::toggleBuildUi()
{
    if (m_buildUi) // Tab: the next page, Shift+Tab: the previous one
    {
        const int step = (SDL_GetModState() & SDL_KMOD_SHIFT) != 0 ? c_buildBarTabs - 1 : 1;
        const int next = (buildBarPage() + step) % c_buildBarTabs;
        armPageItem(next, m_pageSelection[next]);
        return;
    }
    m_buildUi = true;
    armPageItem(m_lastPage, m_pageSelection[m_lastPage]);
}

int GameMatch::buildBarPage() const
{
    return m_mode == EPlayerMode::Build && m_buildCategory >= 0 ? m_buildCategory : m_lastPage;
}

// Sandbox build bar: a tab strip of pages over the open page's items (number keys). Nothing shows in PLAY.
void GameMatch::refreshBuildBar()
{
    GameHud& hud = Globals::gameHud;
    const char* const* c_pageNames = c_buildCategoryNames;
    static constexpr oc::string_view c_tabLabels[c_buildBarTabs] = { "Z Emplacement", "X Unit", "C Structure", "V Production", "B Resource",
        "N Areas" }; // (with the page keys: updateModeSwitching)
    if (!m_buildUi)
    {
        for (int i = 0; i < GameHud::NumSlots; ++i)
            hud.clearSlot(i); // no assigned slot = no bar
        hud.setTabs({}, -1);
        hud.setCounterText("Hint|Build", "Tab or Z-N: build   G: delete   U: upgrade", glm::vec3(0.7f, 0.7f, 0.7f));
        return;
    }
    if (m_mode == EPlayerMode::Upgrade) // one tab; the slots are the filters
    {
        static constexpr oc::string_view c_upgradeTab[1] = { "U Upgrade" };
        static constexpr const char* c_filterLabels[(int)EUpgradeFilter::Count] = { "ALL", "WALL", "GUN", "BLDG" };
        static constexpr const char* c_filterCards[(int)EUpgradeFilter::Count] = {
            "Everything\nThe box takes every building in it.",
            "Walls\nWalls, gates, walkways, wards and the Watch post only.",
            "Guns\nCannons and ballistas only (also those on a walkway).",
            "Buildings\nEverything but the walls and the guns." };
        hud.setTabs(c_upgradeTab, 0);
        for (int i = 0; i < GameHud::NumSlots; ++i)
        {
            if (i >= (int)EUpgradeFilter::Count)
            {
                hud.clearSlot(i);
                continue;
            }
            hud.setSlot(i, c_filterLabels[i], 0);
            hud.setSlotTooltip(i, c_filterCards[i]);
        }
        hud.selectSlot((int)m_upgradeFilter);
        hud.setCounterText("Hint|Build", "Upgrade: LMB drag a box, Shift+drag cancels upgrades, 1-4 or Q/E filter, U back, RMB close",
            glm::vec3(0.45f, 0.85f, 1.0f));
        return;
    }
    const int page = buildBarPage();
    const bool building = m_mode == EPlayerMode::Build;
    const bool beaconOnly = beaconFirst();
    static constexpr oc::string_view c_beaconTab[1] = { "Place the Beacon" };
    if (beaconOnly)
        hud.setTabs(c_beaconTab, 0);
    else
        hud.setTabs(c_tabLabels, page);
    const oc::span<const EStructureType> items = buildCategoryItems(beaconOnly, page);
    for (int i = 0; i < GameHud::NumSlots; ++i)
    {
        if (i >= (int)items.size())
        {
            hud.clearSlot(i);
            continue;
        }
        hud.setSlot(i, c_structureShortNames[(int)items[i]], m_structures.affordableCount(items[i], (uint8)m_team));
        hud.setSlotTooltip(i, m_typeCards[(int)items[i]]);
    }
    const bool armed = building && m_buildSelection >= 0 && m_buildSelection < (int)items.size();
    hud.selectSlot(armed ? m_buildSelection : -1);
    char text[128];
    if (m_mode == EPlayerMode::Delete)
        snprintf(text, sizeof(text), "Delete: click a structure   G: back   RMB: close");
    else if (beaconOnly)
        snprintf(text, sizeof(text), "Beacon: LMB places it (free, built at once). You build everything else in its circle after it.");
    else if (armed && isAreaType(items[m_buildSelection]))
        snprintf(text, sizeof(text), "%s: %s   LMB drag a box, Shift+drag erases, Q/E item, Tab page, RMB close",
            c_pageNames[page], structureTypeName(items[m_buildSelection]));
    else if (armed)
        snprintf(text, sizeof(text), "%s: %s (%.0f stone)   LMB place,%s Q/E item, Tab page, RMB close, MMB look",
            c_pageNames[page], structureTypeName(items[m_buildSelection]), m_structures.mineralCost(items[m_buildSelection]),
            isRotatedPlacement(items[m_buildSelection]) ? " R turn," : "");
    else
        snprintf(text, sizeof(text), "%s: 1-%d, Q/E or click an item   Z-N or Tab page, G delete, U upgrade, RMB close", c_pageNames[page],
            (int)items.size());
    hud.setCounterText("Hint|Build", text, m_mode == EPlayerMode::Delete ? glm::vec3(1.0f, 0.4f, 0.3f) : glm::vec3(1.0f, 0.85f, 0.45f));
}

void GameMatch::stepSelection(int direction)
{
    m_buildUi = true;
    if (m_mode == EPlayerMode::Upgrade) // Q / E: the filters, wrapping
    {
        constexpr int count = (int)EUpgradeFilter::Count;
        m_upgradeFilter = (EUpgradeFilter)(((int)m_upgradeFilter + direction + count) % count);
        refreshBuildHotbar();
        return;
    }
    if (m_mode != EPlayerMode::Build || m_buildCategory < 0)
    {
        armPageItem(m_lastPage, m_pageSelection[m_lastPage]);
        return;
    }
    // One list over all pages, wrapping.
    int page = m_buildCategory;
    int selection = m_buildSelection < 0 ? (direction > 0 ? 0 : (int)buildCategoryItems(beaconFirst(), page).size() - 1) : m_buildSelection + direction;
    if (selection >= (int)buildCategoryItems(beaconFirst(), page).size())
    {
        page = (page + 1) % c_buildBarTabs;
        selection = 0;
    }
    else if (selection < 0)
    {
        page = (page + c_buildBarTabs - 1) % c_buildBarTabs;
        selection = (int)buildCategoryItems(beaconFirst(), page).size() - 1;
    }
    armPageItem(page, selection);
}

// F tap: the helm (or let go of it), else the rally flag at the crosshair. See Ship.md.
void GameMatch::onFTap(const Camera& camera)
{
    if (m_ship.exists() && m_player.entity())
    {
        if (m_piloting)
        {
            m_piloting = false;
            return;
        }
        glm::vec3 deckAim(0.0f);
        bool onDeck = false;
        if (aimGroundPoint(camera, deckAim, &onDeck) && onDeck)
        {
            m_piloting = true;
            if (m_buildUi)
                setMode(EPlayerMode::Select);
            return;
        }
    }
    glm::vec3 aim(0.0f);
    if (aimGroundPoint(camera, aim))
        setRally(true, aim);
}

void GameMatch::setRally(bool active, const glm::vec3& pos)
{
    if (m_rallyMarker)
        Globals::world.removeRootEntity(m_rallyMarker.get());
    m_rallyMarker = EntityPtr();
    m_rallyActive = active;
    m_rallyPos = pos;
    if (!active)
        return;
    m_rallyMarker = Globals::world.spawnAssetFile("Entities/Game/rallyFlag.pre", Transform(pos, 1.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)), true);
    if (m_rallyMarker)
        Globals::world.addRootEntity(m_rallyMarker);
    m_followTimer = 0.0f;
}

void GameMatch::updateModeSwitching()
{
    Input& input = Globals::input;
    const bool focused = input.isWindowHasFocus() && Globals::ui.isViewportFocused();
    if (m_sandboxWorld)
    {
        // The Beacon was placed or removed: the bar's lists changed, so nothing stays armed.
        if (const bool first = beaconFirst(); first != m_beaconFirstWas)
        {
            m_beaconFirstWas = first;
            m_buildSelection = -1;
            m_wallPlacing = false;
            m_cablePainting = false;
            m_cablePendingValid = false;
            for (int& selection : m_pageSelection)
                selection = 0;
            refreshBuildHotbar();
        }
        // F tap: onFTap runs in updateGameInput. F held for a second clears the rally flag.
        const bool fKey = focused && input.isKeyDown(SDL_Scancode::SDL_SCANCODE_F);
        const double now = Globals::time.getElapsedSec(); // the real clock: a hold is a hold, paused or not
        if (fKey && !m_shipKeyWasDown)
        {
            m_fPressTime = now;
            m_fHoldFired = false;
        }
        if (fKey && !m_fHoldFired && now - m_fPressTime >= 1.0)
        {
            m_fHoldFired = true;
            setRally(false, glm::vec3(0.0f));
        }
        if (!fKey && m_shipKeyWasDown && !m_fHoldFired)
            m_fTapPending = true;
        m_shipKeyWasDown = fKey;
        const bool landKey = focused && m_piloting && input.isKeyDown(SDL_Scancode::SDL_SCANCODE_L);
        if (landKey && !m_landKeyWasDown)
            toggleShipLanding();
        m_landKeyWasDown = landKey;
        // Page keys Z X C V B N open the build UI on that page. Not at the helm.
        static constexpr SDL_Scancode c_pageKeys[c_buildBarTabs] = { SDL_Scancode::SDL_SCANCODE_Z, SDL_Scancode::SDL_SCANCODE_X,
            SDL_Scancode::SDL_SCANCODE_C, SDL_Scancode::SDL_SCANCODE_V, SDL_Scancode::SDL_SCANCODE_B, SDL_Scancode::SDL_SCANCODE_N };
        for (int page = 0; page < c_buildBarTabs; ++page)
        {
            const bool down = focused && !m_piloting && input.isKeyDown(c_pageKeys[page]) && (SDL_GetModState() & SDL_KMOD_CTRL) == 0;
            if (down && !m_pageKeyWasDown[page])
            {
                m_buildUi = true;
                armPageItem(page, m_pageSelection[page]);
            }
            m_pageKeyWasDown[page] = down;
        }
        static constexpr SDL_Scancode c_buildKeys[4] = { SDL_Scancode::SDL_SCANCODE_TAB, SDL_Scancode::SDL_SCANCODE_Q,
            SDL_Scancode::SDL_SCANCODE_E, SDL_Scancode::SDL_SCANCODE_G };
        for (int k = 0; k < 4; ++k)
        {
            const bool down = focused && input.isKeyDown(c_buildKeys[k]) && (SDL_GetModState() & SDL_KMOD_CTRL) == 0;
            if (m_piloting)
            {
                // At the helm a build key is the landing key; Q / E turn the landing ghost.
                const bool turnKey = k == 1 || k == 2;
                if (down && !m_buildKeyWasDown[k] && !(m_landPlacing && turnKey) && k != 3)
                {
                    toggleShipLanding();
                    if (turnKey)
                        m_landRotKeyWasDown[k - 1] = true;
                }
                m_buildKeyWasDown[k] = down;
                continue;
            }
            if (down && !m_buildKeyWasDown[k])
                switch (k)
                {
                case 0: toggleBuildUi(); break;
                case 1: stepSelection(-1); break;
                case 2: stepSelection(1); break;
                default: // G: Delete mode, and back to the page from it
                    if (m_mode == EPlayerMode::Delete)
                    {
                        setMode(EPlayerMode::Build);
                        m_buildCategory = m_lastPage;
                    }
                    else
                    {
                        m_buildUi = true;
                        setMode(EPlayerMode::Delete);
                    }
                    refreshBuildHotbar();
                    break;
                }
            m_buildKeyWasDown[k] = down;
        }
    }
    // R turns a rotated placement (the Cannon) while one is armed.
    // U: the UPGRADE MODE, and back from it (to the build page it was opened from, else out of the build UI).
    {
        const bool down = focused && input.isKeyDown(SDL_Scancode::SDL_SCANCODE_U) && (SDL_GetModState() & SDL_KMOD_CTRL) == 0;
        if (down && !m_upgradeKeyWasDown && m_sandboxWorld && !m_piloting)
        {
            if (m_mode == EPlayerMode::Upgrade)
            {
                if (m_upgradeFromPage)
                {
                    setMode(EPlayerMode::Build);
                    m_buildCategory = m_lastPage;
                }
                else
                {
                    setMode(EPlayerMode::Select);
                    m_buildUi = false;
                }
                refreshBuildHotbar();
            }
            else if (!beaconFirst())
            {
                m_upgradeFromPage = m_buildUi && m_mode == EPlayerMode::Build;
                m_buildUi = true;
                setMode(EPlayerMode::Upgrade);
            }
        }
        m_upgradeKeyWasDown = down;
    }
    const bool rotating = isRotatedPlacement(armedType());
    {
        const bool down = focused && input.isKeyDown(SDL_Scancode::SDL_SCANCODE_R);
        if (down && !m_rotateKeyWasDown && rotating)
            m_buildTurn = (m_buildTurn + 1) & 7;
        m_rotateKeyWasDown = down;
    }
    // Grid hotkeys: polled edges on the 12 keys, each mapping straight onto its slot.
    const SDL_Scancode* gridKeys = m_sandboxWorld ? c_gridNumberKeys : c_gridKeys;
    for (int k = 0; k < c_gridSlots; ++k)
    {
        const bool down = focused && input.isKeyDown(gridKeys[k]) && (SDL_GetModState() & SDL_KMOD_CTRL) == 0;
        if (down && !m_gridKeyWasDown[k] && !(rotating && gridKeys[k] == SDL_Scancode::SDL_SCANCODE_R))
        {
            // A selected own barracks takes the number keys as its unit type; a selected own store as its priority.
            const int sel = m_selectedId != 0 ? m_structures.structureIndexById(m_selectedId) : -1;
            const bool ownSel = m_sandboxWorld && !m_buildUi && sel >= 0 && m_structures.structureTeam(sel) == (uint8)m_team;
            if (ownSel && isBarracksType(m_structures.structureType(sel)) && k < (int)oc::size(c_barracksMenu))
                requestSetUnitType(m_selectedId, c_barracksMenu[k]);
            else if (ownSel && hasStorePriority(m_structures.structureType(sel)) && k < (int)EStorePriority::Count)
                requestSetUnitType(m_selectedId, (uint8)k);
            else if (!m_sandboxWorld)
                activateSlot(k);
            else // the build bar: 1, 2, ... are the open page's item slots
                activateSlot(k);
        }
        m_gridKeyWasDown[k] = down;
    }
    // Escape (and Tab outside the sandbox world): one level back.
    const bool backDown = focused && (input.isKeyDown(SDL_Scancode::SDL_SCANCODE_ESCAPE)
        || (!m_sandboxWorld && input.isKeyDown(SDL_Scancode::SDL_SCANCODE_TAB)));
    if (backDown && !m_modeKeyWasDown[0])
        cancelOneLevel();
    m_modeKeyWasDown[0] = backDown;
    // The build UI closes when the mode is back at Select.
    if (m_buildUi && m_mode == EPlayerMode::Select)
    {
        m_buildUi = false;
        refreshBuildHotbar();
    }
    const bool saveDown = focused && input.isKeyDown(SDL_Scancode::SDL_SCANCODE_F9);
    if (saveDown && !m_saveKeyWasDown)
        saveGame();
    m_saveKeyWasDown = saveDown;
    const bool loadDown = focused && input.isKeyDown(SDL_Scancode::SDL_SCANCODE_F10);
    if (loadDown && !m_loadKeyWasDown)
        loadGame();
    m_loadKeyWasDown = loadDown;
}

void GameMatch::showBuildReason(const char* reason)
{
    if (reason == m_shownBuildReason)
        return;
    m_shownBuildReason = reason;
    if (!reason || !reason[0])
        Globals::gameHud.removeCounter("Hint|Can't build");
    else
        Globals::gameHud.setCounterText("Hint|Can't build", reason, glm::vec3(1.0f, 0.4f, 0.3f));
}

void GameMatch::showBuildNote()
{
    if (m_frameBuildNote == m_shownBuildNote)
        return;
    m_shownBuildNote = m_frameBuildNote;
    if (m_shownBuildNote.empty())
        Globals::gameHud.removeCounter("Hint|Land");
    else
        Globals::gameHud.setCounterText("Hint|Land", m_shownBuildNote.c_str(), glm::vec3(1.0f, 0.85f, 0.45f));
}

void GameMatch::disarmBuild()
{
    m_buildSelection = -1;
    m_wallPlacing = false;
    m_cablePainting = false;
    m_cablePendingValid = false;
    refreshBuildHotbar();
}

// ---- placement ----

// Crossing rotation for a facing. Same formula as placeStructure, so the probe covers the cells it will use.
static glm::quat crossingRotation(const glm::vec2& dir)
{
    return glm::angleAxis(std::atan2(-dir.x, -dir.y), glm::vec3(0.0f, 1.0f, 0.0f));
}

// Fill an auto-bent L between two cells, one placement per free cell. A foreign cable on the way becomes a Crossing.
void GameMatch::placeCableLine(EStructureType armed, const glm::vec3& from, const glm::vec3& to)
{
    constexpr float step = StructureSystem::GridCellSize;
    glm::vec3 points[c_cableMaxSegments];
    int count = 0;
    glm::vec3 p = from;
    const auto push = [&] { if (count < c_cableMaxSegments) points[count++] = p; };
    push();
    const glm::vec2 d(to.x - from.x, to.z - from.z);
    const bool xFirst = glm::abs(d.x) >= glm::abs(d.y);
    for (int leg = 0; leg < 2; ++leg)
    {
        const bool alongX = xFirst == (leg == 0);
        const float target = alongX ? to.x : to.z;
        float& axis = alongX ? p.x : p.z;
        while (glm::abs(target - axis) > step * 0.5f && count < c_cableMaxSegments)
        {
            axis += target > axis ? step : -step;
            push();
        }
    }
    const auto sameCell = [](const glm::vec3& a, const glm::vec3& b) {
        return glm::abs(a.x - b.x) < step * 0.5f && glm::abs(a.z - b.z) < step * 0.5f; };
    // points[0] is `from`: the held-back cell when one is pending, else already dealt with.
    for (int i = m_cablePendingValid ? 0 : 1; i < count; ++i)
    {
        if (i == count - 1)
        {
            m_cablePending = points[i];
            m_cablePendingValid = true;
            m_cablePaintLast = points[i];
            return;
        }
        const glm::vec3& next = points[i + 1];
        const int foreign = m_structures.bridgeableAt(next);
        if (foreign >= 0 && conduitMediumOf(m_structures.structureType(foreign)) != cableMediumOf(armed))
        {
            const glm::vec2 dir(glm::sign(next.x - points[i].x), glm::sign(next.z - points[i].z));
            const EStructureType crossing = crossingForMedium(cableMediumOf(armed));
            glm::vec3 at = next;
            if (m_structures.planCrossing(crossing, next, crossingRotation(dir), (uint8)m_team).valid
                && !StructureSystem::actorInFootprint(crossing, next) && fitGround(crossing, at, crossingRotation(dir)))
            {
                requestPlace(crossing, at, glm::vec3(dir.x, 0.0f, dir.y));
                const glm::vec3 farEnd = next + glm::vec3(dir.x, 0.0f, dir.y) * step;
                i += i + 2 < count && sameCell(points[i + 2], farEnd) ? 2 : 1;
                continue;
            }
        }
        glm::vec3 at = points[i];
        const EStructureType piece = roadPieceAt(armed, at);
        if (m_structures.cellsFree(piece, at) && fitGround(piece, at))
            requestPlace(piece, at, glm::vec3(0.0f));
    }
    m_cablePendingValid = false;
    m_cablePaintLast = points[count - 1];
}

void GameMatch::finishCableStroke(EStructureType armed)
{
    glm::vec3 at = m_cablePending;
    const EStructureType piece = roadPieceAt(armed, at);
    if (m_cablePendingValid && m_structures.cellsFree(piece, at) && fitGround(piece, at))
        requestPlace(piece, at, glm::vec3(0.0f));
    m_cablePendingValid = false;
    m_cablePainting = false;
}

// Cable painting: the stroke places the cells the cursor crosses. Release ends it.
void GameMatch::updateCablePlacement(const Camera& camera, EStructureType armed, bool confirmEdge)
{
    const Aim aim = computeAim(camera, armed);
    if (m_cablePainting)
    {
        if (!m_lmbDown)
            finishCableStroke(armed);
        else if (aim.valid && glm::distance(glm::vec2(aim.pos.x, aim.pos.z),
            glm::vec2(m_cablePaintLast.x, m_cablePaintLast.z)) > 0.1f)
            placeCableLine(armed, m_cablePaintLast, aim.pos);
        if (aim.valid)
            drawStructureGhost(aim.type, aim.pos, packColor(glm::vec3(0.3f, 1.0f, 0.4f)));
        return;
    }
    if (!aim.valid)
    {
        updateSelectionClick(camera, confirmEdge, /*allowPick*/ true);
        return;
    }
    m_frameBuildReason = aim.ground != StructureSystem::EGroundFit::Ok ? StructureSystem::groundFitReason(aim.ground)
                                                                        : StructureSystem::baseFitReason(aim.base);
    const uint32 color = packColor(aim.affordable ? glm::vec3(0.3f, 1.0f, 0.4f) : glm::vec3(1.0f, 0.3f, 0.2f));
    drawStructureGhost(aim.type, aim.pos, color);
    if (confirmEdge && aim.affordable)
    {
        m_cablePainting = true;
        m_cablePending = aim.pos;
        m_cablePendingValid = true;
        m_cablePaintLast = aim.pos;
    }
    updateSelectionClick(camera, confirmEdge, /*allowPick*/ !aim.affordable);
}

void GameMatch::updateBuildMode(const Camera& camera, bool confirmEdge, bool cancelEdge)
{
    if (m_buildCategory < 0 || m_buildSelection < 0)
    {
        // Nothing armed: clicks inspect and select, as in Select mode.
        updateSelectionClick(camera, confirmEdge, /*allowPick*/ true);
        updateUnitSelection(camera);
        return;
    }
    const EStructureType armed = armedType();
    if (armed == EStructureType::Count)
    {
        m_buildSelection = -1;
        return;
    }

    // An AREA is a box of tiles (press, drag, release).
    if (isAreaType(armed))
    {
        updateAreaPaint(camera, armed, confirmEdge, cancelEdge);
        return;
    }
    m_areaDragging = false;

    // Cable segments have their own paint input (press + drag).
    if (isCableType(armed))
    {
        if (cancelEdge)
        {
            if (m_cablePainting)
                finishCableStroke(armed); // the held cell was already shown painted - it lands
            else
                disarmBuild();
            return; // NOT consumed: the same press also walks the player
        }
        updateCablePlacement(camera, armed, confirmEdge);
        return;
    }

    // Line drag (Wall, Gate): the press anchors the line; the release queues one placement per segment.
    if (m_wallPlacing)
    {
        if (cancelEdge)
        {
            m_wallPlacing = false;
            return; // NOT consumed: the same press also walks the player
        }
        const bool release = !m_lmbDown;
        const Aim end = computeAim(camera, armed);
        if (end.valid)
        {
            const glm::vec2 span(end.pos.x - m_wallStart.x, end.pos.z - m_wallStart.z);
            const float len = glm::length(span);
            const int segments = glm::clamp((int)(len / c_wallSegmentSpacing) + 1, 1, c_wallMaxSegments);
            const glm::vec2 dir = len > 1e-3f ? span / len : glm::vec2(0.0f);
            // Snap to the placement grid; drop duplicate cells.
            glm::vec3 points[c_wallMaxSegments];
            int count = 0;
            for (int s = 0; s < segments; ++s)
            {
                const glm::vec3 snapped = StructureSystem::snapToGrid(armed,
                    m_wallStart + glm::vec3(dir.x, 0.0f, dir.y) * (c_wallSegmentSpacing * s));
                if (count > 0 && glm::distance(glm::vec2(points[count - 1].x, points[count - 1].z),
                    glm::vec2(snapped.x, snapped.z)) < 0.1f)
                    continue;
                points[count++] = snapped;
            }
            for (int s = 0; s < count; ++s)
            {
                const bool fits = fitGround(armed, points[s]);
                const bool free = fits && m_structures.cellsFree(armed, points[s])
                    && !StructureSystem::actorInFootprint(armed, points[s]);
                drawStructureGhost(armed, points[s],
                    packColor(free ? glm::vec3(0.3f, 1.0f, 0.4f) : glm::vec3(1.0f, 0.3f, 0.2f)));
            }
            if (release)
                for (int s = 0; s < count; ++s)
                    requestPlace(armed, points[s], glm::vec3(0.0f));
        }
        if (release)
            m_wallPlacing = false;
        return;
    }

    if (cancelEdge)
    {
        disarmBuild();
        return;
    }

    const Aim aim = computeAim(camera, armed);
    if (!aim.valid)
    {
        updateSelectionClick(camera, confirmEdge, /*allowPick*/ true);
        return;
    }
    m_frameBuildReason = aim.ground != StructureSystem::EGroundFit::Ok ? StructureSystem::groundFitReason(aim.ground)
                                                                        : StructureSystem::baseFitReason(aim.base);
    const uint32 color = packColor(aim.affordable ? glm::vec3(0.3f, 1.0f, 0.4f) : glm::vec3(1.0f, 0.3f, 0.2f));
    if (aim.ship)
        drawShipGhost(aim.type, aim.local, color);
    else
        drawStructureGhost(aim.type, aim.pos, color);
    if (isEmitterType(aim.type))
        drawCircle(aim.pos + glm::vec3(0.0f, 0.3f, 0.0f), m_structures.emitterReachOf(aim.type) * 0.5f, color, 32);
    if (aim.type == EStructureType::Constructor) // show the build/repair reach it would cover
        drawCircle(aim.pos + glm::vec3(0.0f, 0.3f, 0.0f), m_structures.constructorRange(), color, 40);
    if (isGunType(aim.type))
    {
        // Firing arc (R turns it). The ballista has no near ring.
        glm::vec3 fwd = buildFacing();
        if (aim.ship)
            fwd = m_ship.rotation() * fwd;
        fwd.y = 0.0f;
        fwd = glm::length(fwd) > 1e-4f ? glm::normalize(fwd) : glm::vec3(0.0f, 0.0f, -1.0f);
        const float yaw = std::atan2(-fwd.x, -fwd.z);
        const GameStructureSettings& gs = Globals::settings.game.structures;
        const bool ballista = aim.type == EStructureType::Ballista;
        const float half = glm::radians(glm::clamp(ballista ? gs.ballistaArcDeg : gs.cannonArcDeg, 1.0f, 360.0f) * 0.5f);
        const float range = ballista ? gs.ballistaRange : gs.cannonRange, minRange = ballista ? 0.0f : gs.cannonMinRange;
        const glm::vec3 c = aim.pos + glm::vec3(0.0f, 0.4f, 0.0f);
        const auto at = [&](float a, float r) { return c + glm::vec3(-std::sin(yaw + a), 0.0f, -std::cos(yaw + a)) * r; };
        const uint32 arcColor = packColor(glm::vec3(1.0f, 0.75f, 0.35f));
        constexpr int c_steps = 24;
        for (int k = 0; k < c_steps; ++k)
        {
            const float a0 = -half + 2.0f * half * (float)k / c_steps, a1 = -half + 2.0f * half * (float)(k + 1) / c_steps;
            Globals::rendererVK.addDebugLine(at(a0, range), at(a1, range), arcColor);
            Globals::rendererVK.addDebugLine(at(a0, minRange), at(a1, minRange), arcColor);
        }
        Globals::rendererVK.addDebugLine(at(-half, minRange), at(-half, range), arcColor);
        Globals::rendererVK.addDebugLine(at(half, minRange), at(half, range), arcColor);
        Globals::rendererVK.addDebugLine(c, c + fwd * 2.5f, color);
    }
    if (m_structures.lightBeams())
    {
        if (aim.type == EStructureType::Battery)
            drawCircle(aim.pos + glm::vec3(0.0f, 0.3f, 0.0f), m_structures.lightHubReach(), packColor(glm::vec3(1.0f, 0.85f, 0.4f)), 48);
        if (aim.type == EStructureType::Solar)
            drawCircle(aim.pos + glm::vec3(0.0f, 0.3f, 0.0f), m_structures.mirrorBeamRange(), packColor(glm::vec3(1.0f, 0.85f, 0.4f)), 64);
        if (aim.type == EStructureType::Lens)
            drawCircle(aim.pos + glm::vec3(0.0f, 0.3f, 0.0f), m_structures.lensRange(), packColor(glm::vec3(1.0f, 0.85f, 0.4f)), 64);
    }
    if (aim.type == EStructureType::Searchlight) // how far its cone reaches
        drawCircle(aim.pos + glm::vec3(0.0f, 0.3f, 0.0f), Globals::settings.game.structureParams.searchlightRange, color, 48);
    if (aim.type == EStructureType::House) // show how far it links to a barracks
        drawCircle(aim.pos + glm::vec3(0.0f, 0.3f, 0.0f), m_structures.houseLinkRadius(), color, 48);
    if (aim.type == EStructureType::MedicStation) // show the heal reach
        drawCircle(aim.pos + glm::vec3(0.0f, 0.3f, 0.0f), m_structures.medicHealRadius(), color, 48);
    if (aim.type == EStructureType::Armory || aim.type == EStructureType::MageTower) // where its guards / mages stand
        drawCircle(aim.pos + glm::vec3(0.0f, 0.3f, 0.0f), m_structures.armoryPostRange(), color, 48);
    if (isHarvestType(aim.type) && !aim.ship)
    {
        // Worker range in the area colour, and the tiles in reach.
        const EAreaKind kind = harvestAreaOf(aim.type);
        m_structures.drawGroundRing(aim.pos, m_structures.gatherRange(), packColor(StructureSystem::areaColor(kind)), 64);
        const float range = m_structures.gatherRange();
        const glm::ivec2 lo = StructureSystem::areaCell(aim.pos.x - range, aim.pos.z - range), hi = StructureSystem::areaCell(aim.pos.x + range, aim.pos.z + range);
        int tiles = 0;
        if (m_structures.areaTileCount() > 0)
            for (int cz = lo.y; cz <= hi.y; ++cz)
                for (int cx = lo.x; cx <= hi.x; ++cx)
                    if (const StructureSystem::AreaTile* tile = m_structures.areaAt(cx, cz); tile && tile->kind == kind && tile->team == (uint8)m_team)
                    {
                        const glm::vec3 c = StructureSystem::cellCentre(cx, cz);
                        tiles += (c.x - aim.pos.x) * (c.x - aim.pos.x) + (c.z - aim.pos.z) * (c.z - aim.pos.z) <= range * range ? 1 : 0;
                    }
        m_frameBuildNote = oc::format("{} {} tiles in reach", tiles, structureTypeName(areaTypeOf(kind)));
    }
    if (aim.type == EStructureType::Base && !aim.ship)
    {
        // The Base's land: the build circle, and what stands in it (the survey answers a frame later).
        const float radius = m_structures.baseBuildRadius();
        m_structures.drawGroundRing(aim.pos, radius, color, 128);
        if (const oc::vector<StructureSystem::SurveyRecord>* records = askSurvey(glm::vec2(aim.pos.x, aim.pos.z), radius))
        {
            int trees = 0, rocks = 0;
            for (const StructureSystem::SurveyRecord& r : *records)
            {
                trees += r.wood > 0.0f ? 1 : 0;
                rocks += r.stone > 0.0f ? 1 : 0;
            }
            m_frameBuildNote = oc::format("{} trees, {} rocks", trees, rocks);
        }
        else
            m_frameBuildNote = "surveying...";
    }
    if (confirmEdge && aim.affordable && aim.ship)
        requestShipPlace(aim.type, aim.local, isRotatedPlacement(aim.type) ? m_buildTurn : 0);
    else if (confirmEdge && aim.affordable)
    {
        if (isLineType(aim.type))
        {
            m_wallPlacing = true;
            m_wallStart = aim.pos;
        }
        else
            requestPlace(aim.type, aim.pos, isRotatedPlacement(aim.type) ? buildFacing() : glm::vec3(0.0f));
    }
    // A refused click inspects instead.
    updateSelectionClick(camera, confirmEdge, /*allowPick*/ !aim.affordable);
}

// Area box: the press anchors a corner, the release paints the tiles that fit. Shift erases. See Areas.md.
void GameMatch::updateAreaPaint(const Camera& camera, EStructureType armed, bool confirmEdge, bool cancelEdge)
{
    if (cancelEdge)
    {
        if (m_areaDragging)
            m_areaDragging = false;
        else
            disarmBuild();
        return; // NOT consumed: the same press also walks the player
    }
    const EAreaKind kind = areaKindOf(armed);
    glm::vec3 pos(0.0f);
    bool onDeck = false;
    if (!aimGroundPoint(camera, pos, &onDeck) || onDeck)
    {
        if (!m_lmbDown)
            m_areaDragging = false; // a release off the ground drops the box
        return;
    }
    const glm::ivec2 cell = StructureSystem::areaCell(pos.x, pos.z);
    if (confirmEdge && !m_areaDragging)
    {
        m_areaDragging = true;
        m_areaStart = cell;
        m_areaErase = (SDL_GetModState() & SDL_KMOD_SHIFT) != 0;
    }
    const bool erase = m_areaDragging ? m_areaErase : (SDL_GetModState() & SDL_KMOD_SHIFT) != 0;
    const int maxSide = glm::clamp(Globals::settings.game.structures.areaMaxDrag, 1, StructureSystem::AreaMaxSide);
    const glm::ivec2 start = m_areaDragging ? m_areaStart : cell;
    const glm::ivec2 end = glm::clamp(cell, start - (maxSide - 1), start + (maxSide - 1));
    const glm::ivec2 lo = glm::min(start, end), hi = glm::max(start, end);
    const glm::ivec2 size = hi - lo + 1;

    StructureSystem::AreaOp op;
    op.kind = kind;
    op.erase = erase;
    op.team = (uint8)m_team;
    op.origin = lo;
    op.w = (uint8)size.x;
    op.h = (uint8)size.y;
    op.mask.assign((size_t)(size.x * size.y + 7) / 8, 0);

    const glm::vec3 cLo = StructureSystem::cellCentre(lo.x, lo.y), cHi = StructureSystem::cellCentre(hi.x, hi.y);
    const glm::vec2 centre((cLo.x + cHi.x) * 0.5f, (cLo.z + cHi.z) * 0.5f);
    const float radius = glm::ceil(glm::distance(glm::vec2(cLo.x, cLo.z), glm::vec2(cHi.x, cHi.z)) * 0.5f) + 24.0f;
    const oc::vector<StructureSystem::SurveyRecord>* records = erase ? nullptr : askSurvey(centre, radius);
    glm::vec3 base(0.0f);
    const bool hasBase = m_structures.teamBase((uint8)m_team, base);
    const uint32 fitColor = packColor(erase ? glm::vec3(1.0f, 0.3f, 0.2f) : StructureSystem::areaColor(kind));
    const float half = StructureSystem::GridCellSize * 0.5f - 0.15f;
    int count = 0;
    const char* why = "";
    if (erase || records)
        for (int z = 0; z < size.y; ++z)
            for (int x = 0; x < size.x; ++x)
            {
                const int cx = lo.x + x, cz = lo.y + z;
                float y = 0.0f;
                bool mark = false;
                if (erase)
                {
                    const StructureSystem::AreaTile* tile = m_structures.areaAt(cx, cz);
                    mark = tile && tile->team == (uint8)m_team;
                    y = tile ? tile->y : 0.0f;
                }
                else
                {
                    const StructureSystem::EAreaFit fit = m_structures.areaCellFit(kind, cx, cz, (uint8)m_team, *records, hasBase, base, y);
                    mark = fit == StructureSystem::EAreaFit::Ok;
                    if (fit == StructureSystem::EAreaFit::OffLand)
                        why = hasBase ? "outside the Beacon's circle" : "place the Beacon first";
                    if (mark)
                        op.setBit(x, z);
                }
                if (!mark)
                    continue;
                ++count;
                const glm::vec3 c = StructureSystem::cellCentre(cx, cz) + glm::vec3(0.0f, y + 0.25f, 0.0f); // a cross on the tile
                Globals::rendererVK.addDebugLine(c + glm::vec3(-half, 0.0f, -half), c + glm::vec3(half, 0.0f, half), fitColor);
                Globals::rendererVK.addDebugLine(c + glm::vec3(-half, 0.0f, half), c + glm::vec3(half, 0.0f, -half), fitColor);
            }
    // The box itself, on the ground under the cursor.
    {
        const float y = pos.y + 0.3f;
        const float e = StructureSystem::GridCellSize * 0.5f;
        const glm::vec3 a(cLo.x - e, y, cLo.z - e), b(cHi.x + e, y, cLo.z - e), c(cHi.x + e, y, cHi.z + e), d(cLo.x - e, y, cHi.z + e);
        const uint32 boxColor = packColor(glm::vec3(1.0f));
        Globals::rendererVK.addDebugLine(a, b, boxColor);
        Globals::rendererVK.addDebugLine(b, c, boxColor);
        Globals::rendererVK.addDebugLine(c, d, boxColor);
        Globals::rendererVK.addDebugLine(d, a, boxColor);
    }
    if (!erase && !records)
        m_frameBuildNote = "surveying...";
    else
        m_frameBuildNote = oc::format("{} {} x {}: {} tiles", erase ? "erase" : structureTypeName(armed), size.x, size.y, count);
    if (count == 0 && !erase && records)
        m_frameBuildReason = why[0] ? why : kind == EAreaKind::Field ? "no open ground here" : kind == EAreaKind::Mine ? "no rock near" : "no tree near";

    if (m_areaDragging && !m_lmbDown) // the release
    {
        m_areaDragging = false;
        if (count > 0)
            requestAreaOp(op);
    }
}

void GameMatch::updateDeleteMode(const Camera& camera, bool confirmEdge)
{
    const int hover = hoveredStructure(camera);
    if (hover < 0)
        return;
    const bool deletable = (m_structures.structureType(hover) != EStructureType::Base || m_structures.structureBlueprint(hover))
        && m_structures.structureType(hover) != EStructureType::ShipRail; // (a Base: only its blueprint)
    drawCircle(m_structures.structureGroundPos(hover) + glm::vec3(0.0f, 0.3f, 0.0f), 1.6f,
        packColor(deletable ? glm::vec3(1.0f, 0.25f, 0.2f) : glm::vec3(0.5f, 0.5f, 0.5f)), 20);
    if (confirmEdge && deletable)
    {
        requestDemolish(m_structures.structureId(hover));
        setMode(EPlayerMode::Select);
    }
}

// The tier's colour of the upgrade mode's marks: tier 1 grey, tier 2 blue, tier 3 gold.
static glm::vec3 tierMarkColor(int tier)
{
    static constexpr glm::vec3 c_colors[3] = { glm::vec3(0.7f, 0.7f, 0.75f), glm::vec3(0.25f, 0.7f, 1.0f), glm::vec3(1.0f, 0.75f, 0.15f) };
    return c_colors[glm::clamp(tier, 0, 2)];
}

void GameMatch::updateUpgradeMode(const Camera& camera, bool confirmEdge)
{
    static constexpr float c_markRange = 60.0f; // m around the cursor (or the player) that shows the tier marks
    static constexpr int c_maxSide = 32;        // cells a box spans at most
    glm::vec3 pos(0.0f);
    const bool aimed = aimGroundPoint(camera, pos);
    if (!aimed && !m_lmbDown)
        m_upgradeDragging = false; // a release off the ground drops the box
    const glm::ivec2 cell = StructureSystem::areaCell(pos.x, pos.z);
    if (aimed && confirmEdge && !m_upgradeDragging)
    {
        m_upgradeDragging = true;
        m_upgradeStart = cell;
        m_upgradeCancel = (SDL_GetModState() & SDL_KMOD_SHIFT) != 0;
    }
    const bool cancel = m_upgradeDragging ? m_upgradeCancel : (SDL_GetModState() & SDL_KMOD_SHIFT) != 0;
    const glm::ivec2 start = m_upgradeDragging ? m_upgradeStart : cell;
    const glm::ivec2 end = glm::clamp(cell, start - (c_maxSide - 1), start + (c_maxSide - 1));
    const glm::ivec2 lo = glm::min(start, end), hi = glm::max(start, end);
    const float g = StructureSystem::GridCellSize;
    const glm::vec2 boxMin = glm::vec2(lo) * g, boxMax = glm::vec2(hi + 1) * g;

    glm::vec3 centre = pos;
    if (!aimed && m_player.entity())
        centre = m_player.entity()->pos;
    const auto filterTakes = [&](EStructureType t)
    {
        const bool wall = isLineType(t) || isTowerTopType(t) || t == EStructureType::Walkway;
        switch (m_upgradeFilter)
        {
        case EUpgradeFilter::Walls:     return wall;
        case EUpgradeFilter::Guns:      return isGunType(t);
        case EUpgradeFilter::Buildings: return !wall && !isGunType(t);
        default:                        return true;
        }
    };
    const auto square = [](const glm::vec3& c, float half, uint32 color)
    {
        const glm::vec3 a = c + glm::vec3(-half, 0.0f, -half), b = c + glm::vec3(half, 0.0f, -half);
        const glm::vec3 d = c + glm::vec3(-half, 0.0f, half), e = c + glm::vec3(half, 0.0f, half);
        Globals::rendererVK.addDebugLine(a, b, color);
        Globals::rendererVK.addDebugLine(b, e, color);
        Globals::rendererVK.addDebugLine(e, d, color);
        Globals::rendererVK.addDebugLine(d, a, color);
    };
    const float pulse = 0.5f + 0.5f * std::sin((float)Globals::time.getElapsedSec() * 6.0f);
    m_upgradeIds.clear();
    float stone = 0.0f;
    StructureSystem::EUpgradeFit why = StructureSystem::EUpgradeFit::Ok;
    for (int i = 0; i < m_structures.structureCount(); ++i)
    {
        const EStructureType type = m_structures.structureType(i);
        if (m_structures.structureTeam(i) != (uint8)m_team || !isTierType(type))
            continue;
        const glm::vec3 p = m_structures.structurePos(i);
        float y = 0.0f, half = 0.0f;
        const float footHalf = (float)StructureSystem::footprintCellsOf(type) * g * 0.5f - 0.05f;
        const bool inBox = aimed && filterTakes(type) && p.x + footHalf > boxMin.x && p.x - footHalf < boxMax.x
            && p.z + footHalf > boxMin.y && p.z - footHalf < boxMax.y;
        if ((!inBox && glm::distance(glm::vec2(p.x, p.z), glm::vec2(centre.x, centre.z)) > c_markRange) || !m_structures.tierMarkAt(i, y, half))
            continue;
        // THE MARK: the tier's colour, three lines thick; an upgrade site adds the next tier's colour inside, pulsing.
        const int tier = m_structures.structureTier(i);
        const bool upgrading = m_structures.structureUpgrading(i);
        const glm::vec3 c(p.x, y, p.z);
        const uint32 color = packColor(tierMarkColor(tier) * (inBox ? 1.0f : 0.8f));
        for (int k = 0; k < 3; ++k)
            square(c, half - 0.06f * (float)k, color);
        if (upgrading)
            square(c, half - 0.35f, packColor(tierMarkColor(tier + 1) * (0.4f + 0.6f * pulse)));
        if (!inBox)
            continue;
        // In the box: a cross on what the release starts (the next tier's colour) or cancels (red).
        bool takes = false;
        if (cancel)
            takes = upgrading;
        else if (const StructureSystem::EUpgradeFit fit = m_structures.upgradeFit(i, (uint8)m_team); fit == StructureSystem::EUpgradeFit::Ok)
        {
            takes = true;
            stone += m_structures.structureUpgradeCost(i);
        }
        else if (why == StructureSystem::EUpgradeFit::Ok && fit != StructureSystem::EUpgradeFit::MaxTier
            && fit != StructureSystem::EUpgradeFit::Upgrading)
            why = fit;
        if (!takes)
            continue;
        m_upgradeIds.push_back(m_structures.structureId(i));
        const uint32 cross = packColor(cancel ? glm::vec3(1.0f, 0.3f, 0.2f) : tierMarkColor(tier + 1));
        const float h = half - 0.25f;
        Globals::rendererVK.addDebugLine(c + glm::vec3(-h, 0.0f, -h), c + glm::vec3(h, 0.0f, h), cross);
        Globals::rendererVK.addDebugLine(c + glm::vec3(-h, 0.0f, h), c + glm::vec3(h, 0.0f, -h), cross);
    }
    if (!aimed)
        return;
    // The box itself, on the ground under the cursor.
    {
        const float yb = pos.y + 0.3f;
        const glm::vec3 a(boxMin.x, yb, boxMin.y), b(boxMax.x, yb, boxMin.y), c(boxMax.x, yb, boxMax.y), d(boxMin.x, yb, boxMax.y);
        const uint32 boxColor = packColor(cancel ? glm::vec3(1.0f, 0.5f, 0.4f) : glm::vec3(1.0f));
        Globals::rendererVK.addDebugLine(a, b, boxColor);
        Globals::rendererVK.addDebugLine(b, c, boxColor);
        Globals::rendererVK.addDebugLine(c, d, boxColor);
        Globals::rendererVK.addDebugLine(d, a, boxColor);
    }
    const int count = (int)m_upgradeIds.size();
    if (cancel)
        m_frameBuildNote = oc::format("cancel {} upgrade{}", count, count == 1 ? "" : "s");
    else
        m_frameBuildNote = oc::format("upgrade {}: {:.0f} stone", count, stone);
    if (count == 0 && !cancel && why != StructureSystem::EUpgradeFit::Ok)
        m_frameBuildReason = StructureSystem::upgradeFitReason(why);
    if (m_upgradeDragging && !m_lmbDown) // the release
    {
        m_upgradeDragging = false;
        if (count > 0)
            requestUpgrade(m_upgradeIds, cancel);
    }
}

void GameMatch::updateSelectMode(const Camera& camera, bool confirmEdge, bool /*rmbEdge*/)
{
    updateSelectionClick(camera, confirmEdge, /*allowPick*/ true);
    updateUnitSelection(camera);
}

// ---- selection and orders ----

// Box selection of own units: a drag selects the visible units inside it (Shift adds). A plain click clears.
void GameMatch::updateUnitSelection(const Camera& camera)
{
    static constexpr float c_dragPx = 8.0f;
    const Rect viewport = Globals::ui.getViewportRect();
    const auto groundOf = [&](const glm::vec2& screen, glm::vec3& out)
    {
        const Ray ray = camera.screenToRay(viewport, screen);
        if (ray.dir.y > -1e-4f)
            return false;
        out = ray.origin + ray.dir * (-ray.origin.y / ray.dir.y);
        return true;
    };
    if (m_boxSelectBlocked) // the press belongs to another mode
    {
        m_boxSelectBlocked = m_lmbDown && !m_lmbReleased;
        m_lmbReleased = false;
    }
    else if (m_lmbDown && glm::distance(m_lmbDownPos, m_mousePos) > c_dragPx)
    {
        // Live box: the four screen corners projected onto the ground.
        const glm::vec2 a = m_lmbDownPos, b = m_mousePos;
        const glm::vec2 corners[4] = { a, glm::vec2(b.x, a.y), b, glm::vec2(a.x, b.y) };
        glm::vec3 g[4];
        bool ok = true;
        for (int i = 0; i < 4 && ok; ++i)
            ok = groundOf(corners[i], g[i]);
        if (ok)
        {
            const uint32 col = packColor(glm::vec3(0.4f, 1.0f, 0.5f));
            for (int i = 0; i < 4; ++i)
                Globals::rendererVK.addDebugLine(g[i] + glm::vec3(0.0f, 0.2f, 0.0f), g[(i + 1) % 4] + glm::vec3(0.0f, 0.2f, 0.0f), col);
        }
    }
    if (m_lmbReleased)
    {
        m_lmbReleased = false;
        const bool drag = glm::distance(m_lmbDownPos, m_mousePos) > c_dragPx;
        if (!Globals::input.isKeyDown(SDL_Scancode::SDL_SCANCODE_LSHIFT))
            m_selectedUnits.clear();
        if (drag && !m_isClient)
        {
            const glm::vec2 lo = glm::min(m_lmbDownPos, m_mousePos), hi = glm::max(m_lmbDownPos, m_mousePos);
            oc::vector<Entity*> units;
            NpcSystem::queryVisibleUnits(camera, FLT_MAX, units);
            for (Entity* e : units)
            {
                const GameUnitComponent* u = getComponent<GameUnitComponent>(e);
                if (!u || u->puppet || !u->alive() || u->team != (uint32)m_team)
                    continue;
                glm::vec2 sp;
                if (!camera.worldToScreen(viewport, e->pos, sp))
                    continue;
                if (sp.x < lo.x || sp.x > hi.x || sp.y < lo.y || sp.y > hi.y)
                    continue;
                bool already = false;
                for (const EntityPtr& p : m_selectedUnits)
                    already |= p.get() == e;
                if (!already)
                    m_selectedUnits.push_back(EntityPtr(e));
            }
        }
    }
    pruneSelectedUnits();
    for (const EntityPtr& p : m_selectedUnits)
        drawCircle(glm::vec3(p->pos.x, groundY(p->pos.x, p->pos.z, p->pos.y - 0.85f) + 0.15f, p->pos.z), 0.9f,
            packColor(glm::vec3(0.4f, 1.0f, 0.5f)), 16);
}

void GameMatch::pruneSelectedUnits()
{
    for (size_t i = 0; i < m_selectedUnits.size();)
    {
        const GameUnitComponent* u = getComponent<GameUnitComponent>(m_selectedUnits[i].get());
        if (!u || !u->alive())
            m_selectedUnits.erase(m_selectedUnits.begin() + i);
        else
            ++i;
    }
}

// A barracks route becomes a lane in the flow field, one path per leg.
void GameMatch::seedRouteLane(uint32 structureId)
{
    if (m_isClient)
        return;
    const int index = m_structures.structureIndexById(structureId);
    if (index < 0 || !isBarracksType(m_structures.structureType(index)))
        return;
    const oc::span<const glm::vec3> route = m_structures.structureRoute(index);
    const uint8 team = m_structures.structureTeam(index);
    glm::vec3 from = m_structures.structurePos(index);
    for (const glm::vec3& wp : route)
    {
        Globals::navSystem.seedPath(team, from, wp, laneSeedSpeed(), laneSeedWidth());
        from = wp;
    }
}

// Centroid of the largest cluster of units (single-linkage), so one straggler does not pull the lane.
static bool largestClusterCentroid(oc::span<const EntityPtr> units, float linkRadius, glm::vec3& out)
{
    const size_t n = units.size();
    if (n == 0)
        return false;
    oc::small_vector<int, 64> cluster;   // -1 = unassigned
    oc::small_vector<int, 64> stack;
    for (size_t i = 0; i < n; ++i)
        cluster.push_back(-1);
    const float r2 = linkRadius * linkRadius;
    int best = -1, bestCount = 0;
    glm::vec3 bestSum(0.0f);
    int clusters = 0;
    for (size_t seed = 0; seed < n; ++seed)
    {
        if (cluster[seed] >= 0)
            continue;
        const int id = clusters++;
        int count = 0;
        glm::vec3 sum(0.0f);
        cluster[seed] = id;
        stack.push_back(int(seed));
        while (!stack.empty())
        {
            const int i = stack.back();
            stack.pop_back();
            sum += units[i]->pos;
            ++count;
            for (size_t j = 0; j < n; ++j)
            {
                if (cluster[j] >= 0)
                    continue;
                const glm::vec2 d(units[j]->pos.x - units[i]->pos.x, units[j]->pos.z - units[i]->pos.z);
                if (glm::dot(d, d) <= r2)
                {
                    cluster[j] = id;
                    stack.push_back(int(j));
                }
            }
        }
        if (count > bestCount)
        {
            bestCount = count;
            bestSum = sum;
            best = id;
        }
    }
    if (best < 0)
        return false;
    out = bestSum / float(bestCount);
    return true;
}

// Right-click move order: the player and the selected units walk to a world position.
bool GameMatch::moveOrderAt(const glm::vec3& worldPos, bool includePlayer)
{
    const glm::vec3 dest = clampToOpenGround(glm::vec3(worldPos.x, 0.0f, worldPos.z));
    if (includePlayer)
        m_player.setMoveTarget(dest);
    return orderSelectedUnits(dest, true);
}

// A click on a structure, pushed just outside its footprint so the goal is reachable.
glm::vec3 GameMatch::pointOutsideFootprint(const glm::vec3& clicked, int structure) const
{
    const glm::vec3 center = m_structures.structurePos(structure);
    const float half = StructureSystem::footprintCellsOf(m_structures.structureType(structure))
        * StructureSystem::GridCellSize * 0.5f + 1.2f; // + capsule and a gap
    glm::vec2 d(clicked.x - center.x, clicked.z - center.z);
    const float deepest = glm::max(glm::abs(d.x), glm::abs(d.y));
    if (deepest < half) // inside the inflated footprint: push out to the nearest face
    {
        if (deepest < 1e-3f)
            d = glm::vec2(m_player.bodyPos().x - center.x, m_player.bodyPos().z - center.z);
        const float scale = glm::max(glm::abs(d.x), glm::abs(d.y));
        d = scale > 1e-3f ? d * (half / scale) : glm::vec2(half, 0.0f);
    }
    return glm::vec3(center.x + d.x, 0.0f, center.z + d.y);
}

bool GameMatch::orderSelectedUnits(const glm::vec3& target, bool freshOrder)
{
    for (const EntityPtr& p : m_selectedUnits)
        if (GameUnitComponent* u = getComponent<GameUnitComponent>(p.get()))
            u->orderMove(glm::vec3(target.x, 0.0f, target.z), freshOrder);
    bool laneSeeded = false;
    // A fresh order seeds a lane from the group's largest cluster to the target.
    glm::vec3 groupPos;
    if (freshOrder && largestClusterCentroid(m_selectedUnits, m_settings.selectionClusterRadius, groupPos))
        laneSeeded = Globals::navSystem.seedPath(uint32(m_team), groupPos, target, laneSeedSpeed(), laneSeedWidth());
    return laneSeeded;
}


// Click-to-select, shared by Select and Build. allowPick false: the click belongs to a placement, so only rings draw.
void GameMatch::updateSelectionClick(const Camera& camera, bool confirmEdge, bool allowPick)
{
    const int hover = hoveredStructure(camera);
    if (hover >= 0 && allowPick)
        drawCircle(m_structures.structureGroundPos(hover) + glm::vec3(0.0f, 0.3f, 0.0f), 1.6f,
            packColor(glm::vec3(0.9f, 0.9f, 0.9f)), 20);
    if (confirmEdge && allowPick)
        m_selectedId = hover >= 0 ? m_structures.structureId(hover) : 0;

    int selected = -1;
    if (m_selectedId != 0)
    {
        selected = m_structures.structureIndexById(m_selectedId);
        if (selected < 0)
            m_selectedId = 0;
    }
    if (selected >= 0)
        drawCircle(m_structures.structureGroundPos(selected) + glm::vec3(0.0f, 0.3f, 0.0f), 2.0f,
            packColor(glm::vec3(0.3f, 1.0f, 0.4f)), 24);
}
