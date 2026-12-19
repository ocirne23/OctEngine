export module Settings.Game;

import Core;
import Core.glm;

// The game's settings (Code/Game, plus the unit/structure component baselines Entity reads). Array sizes match
// Game's enums: EStructureType::Count and ENpcType::Count (static_asserts in Game).
export constexpr int GameStructureTypeCount = 43;
export constexpr int GameUnitTypeCount = 13;

// GameMatch: the co-op director, the material loop, base healing, melee, the nav feed and the labels.
export struct GameMatchSettings
{
    // THE WAVES (co-op, at night): sized in BUDGET POINTS, not unit counts (CoopWaves.md, "Wave size").
    int waveBudget = 200;          // points of the first night's first wave
    float nightGrowth = 1.5f;       // x every wave's points per night
    int   nightWaves = 14;            // waves in one night (the first at dusk)
    float waveGrowthPerWave = 0.2f; // each later wave of a night is this much bigger (x the first wave, per wave)
    float waveVariation = 0.4f;       // random +- on a wave's size and on the time to the next one
    float waveCost[GameUnitTypeCount] = { 3.0f, 25.0f, 2.0f, 10.0f, 1.0f,   // Grunt, Brute, Runner, Spitter, Swarm
                                          15.0f, 100.0f, 500.0f, 30.0f, 40.0f, // Elite, Giant, Titan, Lobber, Spawner
                                          5.0f, 8.0f, 50.0f };                 // Warrior, Bulwark, Aegis
    int waveMaxAlive = 40000;         // total AI units cap
    int waveMaxBodies = 10000;       // a wave's bodies cap: past it the mix shifts to the costly types
    // THE LOW-TIER MASS: the fodder types (Swarm, Runner, Grunt) keep at least this share of every wave's bodies. 0 = off.
    float waveFodderShare = 0.6f;
    int waveTargetAlive = 20000;     // ... and at most this many demons alive with it (a wave's cap = this - the alive)
    float waveSpawnAreaPerUnit = 6.0f; // m² of blob per body
    float labelMaxDistance = 120.0f;  // world labels beyond this are not built
    float labelBarDistance = 45.0f;   // m from the CAMERA: a building farther than this shows no bars; its badge stays
    float labelUnitStrength = 1.5f;   // a unit shows a bar only when its health + shield is at least this x the common enemy's in view
    // Unit nav sources are culled to units with ANOTHER team's unit/player within this reach.
    float navUnitSourceReach = 64.0f;
    // A non-AI unit farther than this from every SIM LOD focus seeds a new cluster focus.
    float focusClusterRadius = 40.0f;
    int spawnsPerFrame = 150;       // trickle budget per frame: a huge wave enters over seconds
    bool coopEnemies = true;          // the waves (off: a peaceful building game)
    float sandboxWaveDistance = 70.0f; // the NEAREST a wave spawns to the Base (m); it spawns on the first enemy land from there out
    float sandboxWaveMaxDistance = 400.0f; // ... and the farthest, where the players' land reaches past it
    // THE LIGHT RULES (co-op, CoopLight.md): the waves come at night, daylight burns the demons.
    float startTimeOfDay = 7.0f;      // h: the authority sets the sun cycle's time at the match start (< 0 = keep it)
    float sunlightDps = 20.0f;        // health/s a demon loses in full daylight ...
    float sunlightShare = 0.04f;      // ... + this share of its MAX health per second
    bool fieldsBlockDemons = false;   // on = the fields push every demon, as on the flat maps
    bool demonShadowForm = true;      // a demon outside a player field (and outside daylight) takes no direct damage
    float staffLightRadius = 0.0f;  // m around a player in which a demon is solid (0 = the fields alone)
    float demonSpeed = 0.7f;          // x every demon's MoveSpeed
    float demonFieldSpeed = 0.5f;     // x that again inside a player field
    // THE WEATHER (co-op, CoopWaves.md, "The weather"): spells of dry or wet weather in the Synced "Weather" rows.
    bool coopWeather = true;          // off: the "Weather" rows stay as they are set
    float rainChanceNight = 0.35f;    // the chance that a spell at night is wet
    float rainChanceDay = 0.08f;      // ... and by day
    float rainMin = 0.12f;            // a wet spell's precipitation, between these (mostly light)
    float rainMax = 1.0f;
    float weatherSpellMin = 60.0f;    // s: a spell lasts a random time between these
    float weatherSpellMax = 240.0f;
    float nightColdMin = -6.0f;       // C: the night's temperature offset, at random between these
    float nightColdMax = 0.0f;
    // THE BEACON (the sandbox world, CoopLight.md, "The beacon").
    bool beaconEnabled = true;
    float shroudCoverage = 1.0f;     // the cloud coverage at night
    float shroudDuskSunHeight = 0.0f; // at dusk the clouds close at this sun height (the sine of its elevation)
    float beaconDayStrength = 0.0f; // x the hole's strength in full daylight
    float beaconIgniteDelay = 8.0f;   // s of full night (the clouds closed) before the Beacon turns on
    float beaconGlowSeconds = 1.5f;   // s: a short beam on the Base brightens
    float beaconClimbSeconds = 1.5f;  // s: the beam's tip climbs from the Base to the cloud base
    float beaconPierceSeconds = 5.0f; // s: then the beam tears through the clouds and the hole grows to its size
    float beaconOffShroud = 0.5f;     // at dawn the light goes off when the shroud (1 = closed, 0 = the day's clouds) is down to this
    float beaconFadeSeconds = 8.0f;   // s: the beam fades out over this at dawn
    float beaconCloseSeconds = 40.0f; // s: at dawn, after the light is off, the hole closes over this (calm)
    float beaconCalmSpin = 10.0f;   // deg/min: the vortex's spin with a full Base store
    float beaconPressureSpin = 60.0f; // deg/min: at night with an empty Base store
    float beaconBeamHeight = 80000.0f; // m above the Base
    float beaconBeamTipFade = 0.5f;    // the share of the beam's height over which its glow fades out toward the top (0 = a hard end)
    float beaconLightIntensity = 1.0f; // the beam light's intensity, x the power
    float beaconLightRange = 80.0f; // m from the beam: the end of its halo in the air
    float beaconBeamRadius = 0.75f;   // m: the column's core
    float beaconCloudLight = 0.33f;   // the beam's light on the clouds around the hole (the vortex's eye light), x the power
    // LIGHTNING (the sandbox world, at night, CoopEvents.md). A look only: no damage, no light on surfaces.
    bool lightningEnabled = true;
    float lightningPerMinute = 10.0f;      // flashes per minute at full night (the gaps are random)
    float lightningStrikeShare = 0.33f;    // the share of the flashes with an arc to the ground
    float lightningMinDistance = 100.0f;   // m from the player: the nearest flash
    float lightningMaxDistance = 4000.0f;  // m: the farthest
    float lightningWallShare = 0.2f;      // while the vortex is open: the share placed on its eyewall, high up (never in the hole)
    float lightningDuration = 0.6f;       // s: the time scale of a flash (its 1 to 6 strokes)
    glm::vec3 lightningColor = glm::vec3(0.75f, 0.85f, 1.0f);
    float lightningCloudLight = 8.0f;      // the flash's radiance on the clouds at its centre
    float lightningCloudRadius = 600.0f;   // m: the flash's size in the clouds
    float lightningArcIntensity = 60.0f;   // the arc's glow
    float lightningArcRadius = 1.0f;       // m: the arc's core
    float lightningArcJitter = 0.1f;       // how far the arc zigzags sideways, as a share of its length
    float lightningForkShare = 0.6f;       // the share of the arcs with a side fork
    // THE FOG EFFECTS (the sandbox world, CoopEvents.md): a wave's spawn site, and the fields' clearings.
    float spawnFogDensity = 0.05f;    // 1/m: the bank's extinction at a spawn site (0 = no spawn fog)
    float spawnFogGlow = 0.6f;        // its own glow (the night gives fog no light)
    float spawnFogSeconds = 40.0f;    // how long a site holds its fog
    float spawnBeamGlow = 6.0f;       // the red signal beam at a spawn site, from the ground to the clouds (0 = none)
    float spawnBeamRadius = 1.5f;     // m: its core
    float fieldFogClear = 1.0f;       // 0..1: the share of the fog a field removes inside its bubble (0 = off)
    // The player-inventory material loop.
    float refillRadius = 6.0f;        // metres from a Silo/Base within which the inventory refills
    float refillRate = 15.0f;         // materials/s pulled from the stores
    float buildRadius = 6.0f;         // metres from a blueprint within which a player invests
    float playerBuildRate = 8.0f;     // materials/s a player invests into a blueprint
    // Health regen near an OWN-team Base (owner-computed against the local structure mirror).
    float baseHealRadius = 10.0f;
    float baseHealRate = 15.0f;       // health/s inside the radius
    float meleeDps = 10.0f;           // player melee aura: health/s to enemy units in melee range
    float meleeRadius = 2.5f;         // melee range (m, XZ from the capsule)
    // THE STAFF BEAM (the sandbox world, PLAY, LMB held, Modes.md): a light cone along the aim; a demon in it is solid and burns.
    float staffBeamRange = 22.0f;     // m
    float staffBeamHalfAngleDeg = 4.0f;
    float staffBeamDps = 30.0f;       // health/s to each demon in the beam
    float staffBeamLightPerSec = 6.0f; // staff light/s while it shines (no light left: no beam)
    // THE FOLLOWERS (GameMatch::tickFollowers): a barracks unit goes with its team's nearest player.
    float followRadius = 6.0f;        // m: an idle follower farther than this from its place walks back
    float followLeash = 30.0f;        // m: a follower that hunts farther than this from the player comes back anyway
    float selectionClusterRadius = 12.0f; // link radius of the selection's cluster centroid
};

// GameCamera: the angled top-down follow camera. `distance` is also the live zoom (the camera writes it).
export struct GameCameraSettings
{
    float pitchDeg = 75.0f;
    float distance = 100.0f;
    float minDistance = 6.0f;
    float maxDistance = 250.0f;
    float zoomSpeed = 2.0f;
    float yawSpeed = 120.0f;
    float dragSensitivity = 0.25f;
    float aimHeight = 1.0f;
    // The THIRD-PERSON camera (co-op in the sandbox world): mouse look, the wheel zooms `thirdDistance`.
    float thirdDistance = 4.0f;
    float thirdMinDistance = 1.5f;
    float thirdMaxDistance = 40.0f;
    float thirdSensitivity = 0.0025f; // radians per mouse count
    float thirdMinHeight = 1.0f;      // m: the eye stays this far over the ground under it (0 = off)
    float thirdEyeHeight = 1.4f;  // m above the capsule center: the orbit pivot
};

// GamePlayer: movement, health and the shield battery.
export struct GamePlayerSettings
{
    bool detachCamera = false;          // local-only (not Synced): free-fly view
    bool detachFocus = false;           // local-only: the scene focus follows the fly camera
    float moveSpeed = 4.0f;
    float accel = 30.0f;                // steering force must lose against bubble push
    float jumpSpeed = 6.85f;
    float sprintMult = 2.0f;
    float sprintEnergyPerSec = 15.0f;   // sprint burns the shield battery; emptying it COLLAPSES the shield
    float healthMax = 100.0f;
    float healthDrainRate = 15.0f;      // health/s while unshielded in enemy territory
    float shieldMaxOutput = 1.5f;       // field output while the battery holds ANY charge
    float energyMax = 100.0f;
    float energyRegenRate = 10.0f;      // energy/s refill (battery only - never grows the bubble)
    float energyDrainRate = 50.0f;      // energy/s drained per unit of pressure
    float rebootEnergy = 20.0f;         // collapsed shield restarts once the battery refills to this
    float damageAbsorb = 2.0f;          // shield ENERGY spent per hp of direct damage absorbed (0 = none)
    float coverDrainReduction = 0.75f;  // drain reduction per unit of FRIENDLY field surplus over the own output
    float spawnGraceSec = 1.0f;         // no energy/health drain this long after (re)spawn
    float materialsMax = 100.0f;       // inventory size
    float arriveRadius = 0.8f;          // metres: a move order completes inside this ring
    float damageRadius = 1.0f;          // metres: health drains once the equilibrium shield radius squishes below this
    float shieldPushGain = 10000.0f;    // applied-force -> impulse scale
    float shieldTension = 1.5f;         // SURFACE TENSION: push AND energy drain scale by (1 + tension * pressure)
};

// StructureSystem: costs, the economy, the cable transport, the shield structures, barracks and houses.
export struct GameStructureSettings
{
    float costs[GameStructureTypeCount] = { // indexed by EStructureType
        30.0f,  // Emitter
        40.0f,  // Generator
        25.0f,  // Lumberyard
        40.0f,  // Battery
        30.0f,  // FuelTank
        40.0f,  // Solar
        60.0f,  // Fabricator
        70.0f,  // Bastion
        150.0f, // Barracks
        5.0f,   // Wall (per segment)
        75.0f,  // Turret
        25.0f,  // MineralSilo
        50.0f,  // Constructor
        0.0f,   // Base (the sandbox world: the players place it; the flat maps spawn it)
        2.0f,   // CablePower (per segment)
        2.0f,   // CablePipe
        2.0f,   // CableConveyor
        6.0f,   // CrossingPower
        6.0f,   // CrossingPipe
        6.0f,   // CrossingConveyor
        40.0f,  // House
        50.0f,  // MedicStation
        25.0f,  // Quarry
        3.0f,   // Bridge (per segment)
        8.0f,   // Gate (per segment)
        40.0f,  // Lens
        60.0f,  // Searchlight
        4.0f,   // Walkway (per segment)
        40.0f,  // Armory
        50.0f,  // MageTower
        5.0f,   // ShipRail (spawned with the ship, never placed; prices its repairs)
        40.0f,  // Cannon
        60.0f,  // AmmoWorks
        15.0f,  // AmmoStore
        50.0f,  // WardResist
        50.0f,  // WardAbsorb
        50.0f,  // WardRetaliate
        30.0f,  // WatchPost
        45.0f,  // Ballista
        25.0f,  // Farm
        0.0f,   // AreaField (an area tile is painted, not built)
        0.0f,   // AreaMine
        0.0f,   // AreaTimber
    };
    // HEALTH per type (indexed by EStructureType). A blueprint's health is its build progress; the build and repair price
    // is the type's cost over this health (Construction.md).
    float health[GameStructureTypeCount] = {
        200.0f,  // Emitter (the Lantern)
        200.0f,  // Generator (the Hearth)
        200.0f,  // Lumberyard
        250.0f,  // Battery (the Crystal store)
        200.0f,  // FuelTank
        100.0f,  // Solar (the Mirror)
        250.0f,  // Fabricator
        400.0f,  // Bastion (the Great lantern)
        400.0f,  // Barracks
        1000.0f, // Wall
        300.0f,  // Turret (the Light tower)
        250.0f,  // MineralSilo (the Storehouse)
        200.0f,  // Constructor
        1000.0f, // Base (the Beacon)
        40.0f,   // CablePower
        40.0f,   // CablePipe
        40.0f,   // CableConveyor (the Road)
        60.0f,   // CrossingPower
        60.0f,   // CrossingPipe
        60.0f,   // CrossingConveyor
        150.0f,  // House
        200.0f,  // MedicStation
        200.0f,  // Quarry
        150.0f,  // Bridge
        800.0f,  // Gate
        100.0f,  // Lens
        250.0f,  // Searchlight
        120.0f,  // Walkway
        250.0f,  // Armory
        250.0f,  // MageTower
        600.0f,  // ShipRail
        300.0f,  // Cannon
        300.0f,  // AmmoWorks
        120.0f,  // AmmoStore
        200.0f,  // WardResist
        200.0f,  // WardAbsorb
        200.0f,  // WardRetaliate
        400.0f,  // WatchPost
        250.0f,  // Ballista
        200.0f,  // Farm
        1.0f,    // AreaField (an area tile: no structure, nothing reads this)
        1.0f,    // AreaMine
        1.0f,    // AreaTimber
    };
    // THE WARDS (Wards.md): a ward pays for its protection from its light store; an empty ward switches off until it is back at wardRestart.
    float wardCapacity = 200.0f;      // light a ward holds
    float wardIntake = 2.0f;          // light/s a ward takes at most (its refill limit)
    float wardRestart = 0.25f;        // the share of the store an empty ward refills to before it switches on again
    int   wardWalls = 16;            // wall and gate segments one ward reaches
    float wardResist = 0.4f;         // RESIST: the share of every hit it takes off
    float wardResistCost = 0.2f;      // light per health it took off
    float wardAbsorbShield = 200.0f;  // ABSORB: each segment's shield (health it takes before the wall; after the resist)
    float wardAbsorbRegen = 3.0f;     // health/s each segment's shield grows back
    float wardAbsorbDelay = 4.0f;     // s after the segment's last hit before its shield grows back
    float wardAbsorbCost = 0.1f;      // light per health of shield grown back
    float wardRetaliate = 0.5f;       // RETALIATE: the share of every bite sent back to the biter (before the resist)
    float wardRetaliateCost = 0.15f;  // light per damage sent back
    // THE CANNON and MUNITIONS (Munitions.md): an arcing splash shell, fired in an arc around its facing.
    float cannonRange = 45.0f;        // m
    float cannonMinRange = 10.0f;      // m: nothing closer (the shell would land on its own wall)
    float cannonAimPastWall = 2.0f;    // m: with a wall in front of the target (on the gun's side) the shell lands this far past it (0 = off)
    int   cannonWallLobSteps = 2;      // ... and the lob starts this many steps higher (0 = the lowest clear one)
    float cannonArcDeg = 120.0f;      // the arc it fires in, centred on its facing
    float cannonFireInterval = 3.0f;  // s between two shots
    float cannonShotSpeed = 20.0f;    // m/s: the shell's horizontal speed (the flight time follows the distance)
    float cannonAmmoCapacity = 10.0f;  // munitions it holds (one per shot)
    float cannonTurnRate = 60.0f;     // deg/s the gun turns to aim
    // THE CREW (Munitions.md): workers man a cannon; it fires only with one at the gun.
    int   cannonCrew = 2;
    float cannonCallRange = 60.0f;    // m
    float cannonStandDown = 15.0f;    // s
    // THE BALLISTA (Munitions.md): a gun like the cannon that fires a fast, nearly flat bolt.
    float ballistaRange = 48.0f;         // m
    float ballistaArcDeg = 175.0f;        // the arc it fires in, centred on its facing
    float ballistaFireInterval = 2.5f;    // s between two shots
    float ballistaBoltSpeed = 45.0f;      // m/s
    float ballistaAmmoCapacity = 10.0f;   // munitions it holds (one per bolt)
    // THE WATCH POST (Armory.md).
    float watchPostRangeMult = 2.0f;      // x a guard's / a mage's range while it stands on a Watch post
    float ammoRate = 0.5f;            // munitions/s an Ammo works makes with full staff
    float ammoStonePer = 1.0f;        // stone per munition
    float ammoLightPer = 1.0f;       // light per munition
    int   workersAmmo = 2;            // workers an Ammo works needs
    float ammoWorksBuffer = 50.0f;    // munitions (and stone) it holds
    float ammoStoreCapacity = 50.0f;  // munitions an Ammo store banks
    // THE BLAST (Munitions.md): an Ammo store destroyed with munitions inside explodes; both values scale with the munitions.
    float ammoBlastRadius = 8.0f;     // m
    float ammoBlastDamage = 400.0f;
    // RUBBLE (Construction.md): share of a destroyed building's cost to build it up again. 0 = no rubble.
    float rubbleCost = 0.5f;
    float rubbleSafeRadius = 30.0f; // m: rubble is not built up while a living enemy unit is this near (0 = always)
    // THE TIERS (Game/Private/Tiers.cpp): a building is upgraded twice. Each pair is [tier 2, tier 3]; tier 1 is x1.
    float tierCostMult[2] = { 2.0f, 6.0f };        // the upgrade's stone, x the type's cost
    float beaconTierCost[2] = { 500.0f, 3000.0f }; // the Beacon's upgrades (its own cost is 0)
    float tierHealth[2] = { 1.5f, 2.25f };         // health, every type but the wall and the gate
    float wallTierHealth[2] = { 2.0f, 3.0f };      // the wall's and the gate's health
    float wallTierBreach[2] = { 1.5f, 2.0f };      // ... and the enemy's breach cost through them
    float tierStat[2] = { 1.25f, 1.5f };           // a field's reach and strength, a tower's range and damage, the cannon's splash, the healer
    float tierOutput[2] = { 1.5f, 2.0f };          // production, the builder's rate, the wards' effect, the lens
    float tierCapacity[2] = { 2.0f, 3.0f };        // the stores
    float tierPopulation[2] = { 1.5f, 2.0f };      // the barracks' population cap
    int armoryTierGuards[2] = { 15, 20 };
    int mageTierCount[2] = { 8, 12 };
    int houseTierWorkers[2] = { 8, 12 };
    float houseTierFood[2] = { 15.0f, 20.0f };
    int harvestTierWorkers[2] = { 6, 8 };
    float harvestTierStore[2] = { 150.0f, 200.0f };
    float harvestTierRange[2] = { 1.25f, 1.5f };   // x "Worker range"
    float builderTierStore[2] = { 150.0f, 200.0f }; // the Builder's hut's stone store (tier 1: "Builder's hut stone store")
    int ballistaTierPierce[2] = { 6, 8 };
    float ballistaTierReload[2] = { 0.85f, 0.7f }; // x its fire interval
    float cannonTierReload[2] = { 1.0f, 0.85f };
    float watchPostTierRange[2] = { 2.5f, 3.0f };  // x a guard's range on its top (tier 1: "Watch post range (x)")
    float startMinerals = 250.0f;
    // THE BASE'S LAND (the sandbox world, Economy.md): areas and builds only within baseBuildRadius (m, flat) of the Base.
    float baseBuildRadius = 100.0f;
    // THE AREAS AND THE HARVEST (Areas.md).
    float gatherRange = 48.0f;
    float harvestBuffer = 100.0f;                     // the building's store of its good; a full one leaves by CART
    float areaRegrow[3] = { 120.0f, 120.0f, 120.0f };    // s, by area kind
    float gatherTime = 12.0f;                         // s of work on the tile for one load
    float seedTime = 6.0f;                            // s of work to SEED a bare field
    float gatherLoad[3] = { 3.0f, 4.0f, 4.0f };       // by area kind (Field: food, Mine: stone, Timber: wood)
    float areaReach[3] = { 2.5f, 5.0f, 6.0f };        // m. Field: no tree or rock this near the tile. Mine: a rock, Timber: a tree this near
    int   areaMaxDrag = 24;                           // tiles along a side of one painted box
    float foodCapacity = 1000.0f;                     // food: the Storehouse's
    float foodBaseCapacity = 1000.0f;                  // ... and the Base's (a storage of food too)
    float startFood = 200.0f;                         // food in a new Base
    float baseIncome = 0.5f;  // stone/s the Base makes by itself
    float placeRange = 30.0f;
    float cableThroughput[3] = { 20.0f, 4.0f, 4.0f }; // by MEDIUM (energy, fuel, minerals): a segment's OUT-RATE in cells/s
    // The transport tick (Transport.md).
    float transportTickHz = 10.0f;
    int transportSubsteps = 4;
    int transportSpread = 4;
    int cellsPerSegment[3] = { 2, 1, 1 }; // soft capacity of one segment by MEDIUM
    float storageLowMark = 0.25f;     // storage pushes while its port node is at/below this fill
    float storageHighMark = 0.75f;    // ... and pulls while at/above this (hysteresis between)
    int statTransportNodes = 0;       // read-only stats, written by StructureSystem
    int statTransportTicks = 0;
    // LIGHT ON BEAMS (BeamLight.md): light moves between the buildings and their hubs, not as cells on the power cables.
    bool lightBeams = true;           // off = the cell flow on power cables
    float mirrorBeamRange = 60.0f;    // m: a Mirror reaches a hub this far away
    float lightHubReach = 30.0f;      // m: a hub feeds the consumers this near (and a Hearth reaches a hub this far)
    float lightHubLinkRange = 60.0f;  // m: two hubs this near share their light
    float lensRange = 32.0f;        // m: a Lens sends its beam to a hub (or another Lens) this far away
    float lensBuffer = 40.0f;         // the light a Lens holds: what is on its way through it
    float lensRate = 60.0f;           // light/s a Lens's store moves in its hub network
    float lightBeamRate = 20.0f;      // light/s a producer sends
    float lightFeedRate = 10.0f;      // light/s a consumer takes (the turret keeps its own intake)
    float lightShareRate = 10.0f;     // light/s between two hubs
    // The look of a link's beam: glow, core, and how far it lights surfaces.
    float mirrorGlitterRate = 14.0f;  // sparks/s on a mirror's beam in full daylight (Effects/light_glitter.pfx; 0 = none)
    float lightBeamGlow = 1.5f;       // at the full flow
    int lightBeamLitCount = 0;       // moving links that also light surfaces, best first (every one glows)
    float lightBeamFullFlow = 20.0f;  // light/s at which a beam has its full glow and radius (less light = less beam)
    float lightBeamRadius = 0.35f;    // m, at the full flow (half of it at no flow)
    float lightBeamGlowRange = 8.0f;  // m
    // THE CARRIERS (Carriers.md): wood and stone move by walkers on the road, not as cells on the cables.
    bool carriers = true;             // off = the cell flow on pipelines and conveyors
    float carrierLoad = 10.0f;        // goods a walker carries
    float carrierCartLoad = 100.0f;   // goods in a CART: a trip between two storages
    float cartMinFillGap = 0.15f;     // two storages' fills (of a full store) must differ by this for a cart trip
    float cartUrgentFillGap = 0.2f;  // ... and from this gap on the cart goes before the loads at the pickup
    float carrierSpeed = 3.5f;        // m/s
    // THE ARMORY'S GUARDS (Armory.md): free workers with a bow.
    float armoryRange = 60.0f;     // m: an enemy unit this near calls the guards out
    float guardGiveUp = 12.0f;     // s at its post with nothing to shoot: the guard becomes a free worker again
    float armoryRecallWait = 20.0f; // s before an Armory calls a new guard after one gave up
    float armoryPostRange = 25.0f;   // m: the posts lie this near the Armory
    int   armoryGuards = 10;          // guards one Armory arms at most (the Beacon too)
    float armoryStandDown = 10.0f;    // s with no enemy in range before the guards go back to work
    float guardRange = 20.0f;         // m: a guard shoots the nearest enemy unit within this
    float guardDamage = 12.0f;        // per shot (it never misses, and nothing blocks it)
    float guardInterval = 1.2f;       // s between a guard's shots
    float guardArrowSpeed = 30.0f;    // m/s: the drawn arrow's speed - the hit lands when it arrives
    float guardArrowGravity = 3.0f;   // x the gravity an arcing arrow's flight time follows
    // THE MAGES (Armory.md): walkers that lob a small FIREBALL at the nearest enemy unit.
    int   mageCount = 5;           // mages one Mage tower arms at most
    float mageRange = 16.0f;          // m: the reach it picks a target in
    float mageFireInterval = 1.5f;    // s between a mage's fireballs
    float mageShotSpeed = 14.0f;      // m/s: the fireball's horizontal speed (the flight time follows the distance)
    float carrierBuildRate = 2.0f;    // stone/s a walker puts into the blueprint or the damaged structure it stands at
    int   carriersPerBuilding = 6;    // walkers one sending building can have at most
    float internalBuffer = 30.0f;     // a walker delivers only where its whole load fits
    float builderStore = 100.0f;      // the Builder's hut's stone store (tier 1); its stone comes by CART
    float emitterBuffer = 50.0f;      // the shield emitters' energy stores (their pressure draw spikes)
    float bastionBuffer = 150.0f;
    float generatorBuffer = 30.0f;
    // THE CRYSTAL STORE (BeamLight.md, "The light balance").
    float batteryCapacity = 1500.0f;
    float generatorFuelTank = 30.0f;
    float fuelTankCapacity = 1000.0f;    // wood: the Storehouse's (and the Woodshed's)
    float mineralSiloCapacity = 1000.0f; // stone: the Storehouse's
    float mineralBaseCapacity = 250.0f;
    float barracksUnitHealthMult = 5.0f;  // x the prefab's HealthMax for a unit a barracks makes (the demons keep theirs)
    float barracksUnitDamageMult = 2.0f;  // x its AttackDamage and StructureDamage
    float barracksUnitShieldDrain = 6.0f; // battery energy/s a barracks unit takes from the enemy unit bubble it stands in
    // THE LIGHT BALANCE (BeamLight.md, "The light balance"): the per-second rates below and their defaults.
    float genEnergyPerSec = 1.0f;     // the Hearth (fuelBurnRate wood/s for this much light)
    float solarEnergyPerSec = 0.33f;
    float solarDaylight = 1.0f;       // runtime (GameMatch): x the solar yield - the daylight in the sandbox world, else 1
    float fuelBurnRate = 0.5f;
    float fabricatorMineralsPerSec = 2.0f;
    float fabricatorFuelPerSec = 1.0f;
    float fabricatorEnergyPerSec = 1.0f;
    float pressureDrawTension = 1.5f;
    float emitterEnergyPerSec = 0.75f;
    float emitterOutput = 1.2f;
    float emitterReach = 54.0f;
    // The Base's shield: it pays for itself from the Base's own energy store.
    float baseEnergyCapacity = 1500.0f; // the same as one Crystal store
    float baseShieldEnergyPerSec = 1.5f; // the field's standing draw AND the Base's own generation: its idle field is free
    float baseShieldOutput = 2.4f;
    float baseShieldReach = 75.0f;
    float bastionEnergyPerSec = 2.0f;
    float bastionOutput = 2.6f;
    float bastionReach = 90.0f;
    float emitterPressureDraw = 3.0f;
    float emitterShrinkTime = 1.5f;
    float emitterGrowTime = 0.5f;
    float emitterRestartCharge = 6.0f;
    float emitterWarnCharge = 0.35f;  // store fraction below which a field's shell flickers (0 = never)
    // FIELDS SLEEP BY DAY (BeamLight.md). fieldNight is runtime (GameMatch): 0 = full day .. 1 = night; 1 in the other modes.
    float fieldNight = 1.0f;
    float fieldDayAlpha = 0.15f;      // x the shell alpha of a sleeping field (the shell's glow and its light follow it)
    float constructorRange = 27.0f;
    float constructorBuildRate = 4.0f;
    float constructorRepairRate = 20.0f; // the most health/s one Builder's hut repairs a BUILT structure with
    float constructorTurnRate = 90.0f;   // deg/s its focus crystal turns to the work (it builds only while the crystal points at it)
    float constructorStreamRate = 14.0f; // stones/s in the stream from the crystal to the work (0 = no stream)
    float waypointRadius = 3.0f;
    int wallBreachCost = 10;          // a wall cell costs (1 + this) x 2 m of walking in the enemy fields
    bool cheatInstantBuild = false;
    // Sandbox ground test: the height spread under a footprint (m) may not pass this. 0 = no limit.
    float maxGroundStep = 0.0f;
    // Per UNIT TYPE (ENpcType order): the FOOD a barracks pays per spawned unit and the POPULATION the unit holds.
    float spawnEnergy[GameUnitTypeCount] = { 5.0f, 20.0f, 6.0f, 9.0f, 2.0f, 15.0f, 40.0f, 80.0f, 15.0f, 30.0f, 12.0f, 15.0f, 45.0f };
    int unitPopulation[GameUnitTypeCount] = { 2, 5, 2, 4, 1, 4, 8, 16, 4, 8, 3, 3, 8 };
    // WORKERS: production runs on population, not on light (Economy.md).
    int baseWorkers = 10;
    int houseWorkers = 5;
    // A HOUSE EATS (Economy.md): with no food it gives ONE worker.
    float houseFood = 10.0f;
    float houseFoodPerWorkerMin = 0.5f; // a house eats this per minute for each of its tier's workers
    int workersHarvest = 4;           // a Lumberyard, a Quarry, a Farm: the workers that walk to its area's tiles
    int workersFabricator = 3;
    int workersConstructor = 2;
    int workersGenerator = 1;
    int barracksPopulation = 20;      // a barracks' own population cap
    int housePopulation = 5;        // added per linked house
    float houseLinkRadius = 25.0f;
};

// NpcSystem: the far tick, the seeded lanes, shot speeds and the strike visuals.
export struct GameNpcSettings
{
    float farInterval = 0.5f;         // SIM LOD far tick interval (s)
    int farTicked = 0;                // live readout: units moved by the last far tick (written by NpcSystem)
    // Seeded lanes: a player ORDER writes a strong, wide lane; a STUCK unit's request is a hint.
    float orderLaneSpeed = 10.0f;
    float stuckLaneSpeed = 10.0f;
    float laneWidth = 3.0f;           // metres PAINTED (0 = one cell)
    float spitterShotSpeed = 18.0f;
    float lobberShotSpeed = 14.0f;    // ShotKind 1: the slow splash shell
    float beamLifetime = 0.5f;        // the turret's column of light: seconds from full to gone
    float beamGlow = 3.4f;          // its glow at the moment of the shot
    float beamRadius = 0.3f;          // m: its core at the moment of the shot (it thins as it fades)
    float hitLifetime = 0.25f;        // melee hit line + its flash
    float flashIntensity = 1.0f;    // multiplier on the turret muzzle light's peak
};

// The shared unit-sim baseline (GameUnitComponent::params). localTeam and huntSeedTeam are runtime: the game sets them per match.
export struct GameUnitParams
{
    float energyDrainRate = 25.0f; // energy/s per unit of pressure (player shield rule, no regen)
    float shieldDrainShare = 0.03f; // + this share of the battery per second at the iso pressure (x pressure / iso, up to 4x)
    float tension = 1.5f;          // drain + push scale by (1 + tension*pressure)
    float fieldDps = 1.0f;        // health/s in an enemy field: shield-less by exposure depth; a shielded one once collapsed (0: none)
    float fieldDpsMult = 1.0f;
    float fieldPushStart = 0.7f;   // push ramp start (x iso): below it no shove, so units reach the damage band
    float emitterDrainMult = 0.08f;   // x each unit's EmitterDrain: energy/s drained from a unit in an emitter's bubble
    float structureBiteMult = 0.5f; // a unit's bite on a STRUCTURE: x its StructureDamage (a hit on a unit or a player is not scaled)
    float strainRange = 20.0f;     // planar reach (m) of the siege drain: the Bastion's bubble radius
    float damageAbsorb = 2.0f;     // shield energy per hp of direct damage absorbed before health
    float damageRadius = 0.6f;     // equilibrium radius below this + pressure = exposure damage
    float pushGain = 20000.0f;     // the field push on a unit with its own bubble (its emitter's readback); a shield-less unit is never pushed
    float shieldedPushMult = 0.2f; // x the push on a unit with its own bubble while its battery holds
    float retargetInterval = 5.0f;
    float wanderSpeedMult = 0.25f;
    float wanderSpeedMax = 0.75f;  // m/s
    int localTeam = -1;            // the VIEWER's team: its units tint green on every instance
    int huntSeedTeam = -1;         // the ONE team whose lanes also point at HUNTED targets (the co-op AI); others seed routes only
    float targetSearchRadius = 15.0f; // LOCAL harassment only: the barracks route does the delivery
    float maxSpeed = 12.0f;        // absolute m/s cap on every unit body, every tick, any cause (field shoves included)
    float waypointRadius = 3.0f;
    float farSpreadDeg = 40.0f;    // far walk: persistent per-unit heading bias so a wave fans out
    float routeEngageRadius = 5.0f;  // marching a route: an enemy this near is engaged, then resumed
    float orderBreakRadius = 15.0f;  // a MOVE ORDER drops at the first enemy structure this near
    float voidY = -3.0f;           // checked by the full sim AND the far tick
    float heightLimit = 5.0f;      // world Y ceiling for units AND player capsules (GamePlayer too)
    bool flatGround = true;        // runtime (GameMatch): false in the sandbox terrain world (no height ceiling, void floor or bite window)
    // Runtime (GameMatch, the co-op light rules, CoopLight.md; the other modes keep the defaults):
    bool fieldPush = true;         // false = an enemy field does not push a unit (it walks in and burns); a prefab's `FieldBlocked true` keeps the push
    uint32 revealPuff = 0xFFFFFFFFu; // runtime (GameMatch): puff stream for the smoke of a shadow turning solid; UINT32_MAX = none
    uint32 deathPuff = 0xFFFFFFFFu;  // runtime (GameMatch): the same for the burst of an enemy unit that dies
    int shadowTeam = -1;           // the team that is SHADOW outside an opposing field: no direct damage, no turret
                                   // lock (-1 = none); daylight makes it solid
    // THE PLAYERS' STAFF LIGHT (runtime, GameMatch): a shadow-team unit this near a player is solid. Per point: x, y, z, radius.
    // THE FAR TICK's ground (runtime, sandbox world; null = a far unit keeps its height): the terrain height at a point, or the fallback.
    float (*farGround)(float x, float z, float fallback) = nullptr;
    float farLift = 2.5f;
    float lightPoints[8][4]{};
    int lightPointCount = 0;
    // THE LIGHT CONES (runtime: searchlights and mages via StructureSystem::publishSearchlights, staff beams via GameMatch).
    // Per cone: x, z, range, direction (x, z), cos of the half angle, owner team, health/s; [8] source y, [9] direction y,
    // [10] kind: 0 = FLAT wedge (ground height ignored), 1 = 3D CONE (staff beam; direction is a unit vector).
    // A unit of another team in one is solid and loses that cone's health/s.
    static constexpr int MaxLightCones = 48;
    float lightCones[MaxLightCones][11]{};
    int lightConeCount = 0;
    // THE FIELD ZONES (runtime, GameMatch, terrain world): fieldZoneTeam's field bubbles as spheres (x, y, z, radius).
    // A unit of another team inside one, measured flat, is in the field.
    float fieldZones[64][4]{};
    int fieldZoneCount = 0;
    int fieldZoneTeam = -1;
    int slowTeam = -1;             // the team whose units walk slower (runtime; -1 = none): x slowMult, and
    float slowMult = 1.0f;         // x fieldSlowMult more while a unit stands in an opposing field
    float fieldSlowMult = 1.0f;
    int sunBurnTeam = -1;          // the team daylight burns (-1 = none)
    float sunDps = 0.0f;           // health/s that team loses now: "Sunlight damage/s" x the daylight ...
    float sunShare = 0.0f;         // ... + this share of its max health per second: "Sunlight damage (share of health/s)" x the daylight
    float sunBurn(float healthMax) const { return sunDps + sunShare * healthMax; } // health/s a unit of sunBurnTeam loses now
    bool navEnabled = true;
    // steerHeading weights (Nav/Steering.md, "Tweaks: Game/Nav").
    float steerGoal = 0.3f;
    float steerFlow = 1.0f;        // a lane is a proven route: outweighs walking straight at the goal
    float flowSplatGain = 0.5f;    // scale on the MEASURED velocity splatted into the lane (0 = no trail)
    float steerPersist = 0.4f;
    float targetTrackRadius = 5.0f; // geodesic m: closer = field-tracking beats the (laggy) seeded lane
    float steerTrackGoal = 1.5f;   // goal weight floor while tracking
    float trackFlowMult = 0.15f;   // lane weight multiplier while tracking
    float navFollowRadius = 40.0f; // geodesic m: no target, but walk the crowd lane if one is here
    float steerPressure = 0.5f;
    float pressureKnee = 0.23f;    // pressure gradient scoring 0.5 (x/(x+knee))
    float flowKnee = 0.15f;        // lane speed scoring 0.5, as a fraction of moveSpeed
    float orderFlowBlind = 0.0f;   // s a freshly ordered unit ignores the lane (so it can turn around)
    float seedRequestInterval = 1.0f;
    float unstickAfter = 1.0f;     // s of stall after which goal/persistence are dropped
    float presencePressure = 0.01f; // pressure every unit injects per tick (x60/s)
    float steerLook = 6.0f;        // metres of whisker (min; scales with speed)
    float steerCornerClip = 0.7f;
    float steerWall = 1.0f;
    float wallKeep = 0.9f;         // metres beyond the body radius the wall push reaches
    float stuckPressure = 0.5f;    // pressure a stalled unit injects per second (x stall, <= 1.5)
};

// The structures' machine baseline (GameStructureComponent::params refers to Globals::settings.game.structureParams).
export struct GameStructureParams
{
    float fieldDamageRate = 3.0f; // health/s while an enemy team's bubble owns the query point (x the depth in it)
    float turretRange = 18.0f;
    float turretFireInterval = 0.6f;
    float turretShotEnergy = 0.5f; // light on beams fills in fractions. With "Light beams" OFF it must be a WHOLE number (whole cells)
    float turretDamage = 12.5f;
    // THE SEARCHLIGHT (Structures.md): a cone of light that turns to the nearest demon in range; its demons are solid and burn.
    float searchlightRange = 40.0f;
    float searchlightHalfAngleDeg = 11.0f;
    float searchlightDps = 1.0f;         // health/s to EACH unit in the cone
    float searchlightEnergyPerSec = 0.33f;  // while it shines
    float searchlightTurnDegPerSec = 30.0f;
    // The spot on the ground and the demons scales by (range / 26)^2, so its far end is as bright at any range.
    float searchlightIntensity = 2500.0f;
    float medicRange = 12.0f;
    float medicHealRate = 40.0f;   // health/s AND battery energy/s per body (stations stack)
    float medicHealCost = 0.5f;    // light to heal a unit from 0 to full health, x its spawn energy (paid per health healed)
};

// THE FACTION LAYER (Game:Faction, the sandbox world): whose land each cell is, and how that spreads.
export struct GameFactionSettings
{
    bool enabled = true;
    float cellSize = 4.0f;         // m; read when the grid is made
    // Land at the start: 0 = enemy, 128 = neutral, 255 = players. Read when the grid is made. 127 (default) = under neutral:
    // no tint by day; the NIGHT shows all land under neutral as the full enemy look (Renderer::setFactionNight).
    int startValue = 127;
    float sweepSeconds = 2.0f;     // one pass of the spread over the active area takes this long
    float sourceSeconds = 45.0f;   // land at a source's centre goes to its side over about this long
    float diffusion = 0.02f;       // per second: how fast a cell follows its neighbours
    float baseRadius = 150.0f;     // m: the Base's player source
    float fieldRadiusScale = 2.0f; // x a field bubble's radius: its player source
    float enemySiteRadius = 120.0f; // m: the enemy source at a wave's spawn site, while its fog stands
    // THE ENEMY OUTPOSTS (GameMatch::tickOutposts): a ring of dark beacons around the Base, each an enemy source.
    bool outpostsEnabled = true;
    int outpostCount = 8;            // on a regular polygon around the Base. Read when the ring is made
    float outpostDistance = 600.0f;  // m from the Base. Read when the ring is made
    float outpostRadius = 350.0f;  // m: an outpost's enemy source
    float outpostBeamHeight = 300.0f;    // m
    float outpostBeamRadius = 0.4f;      // m: the beam's core
    float outpostBeamTipFade = 0.6f;     // the share of the beam's height over which it fades out toward the top (0 = a hard end)
    float outpostBeamIntensity = 2.0f;   // the beam's glow in the air
    float outpostBeamRange = 60.0f;      // m: where the beam's halo ends
};

// GameSound ("Game/Sound"): the volumes per group and the voice budget.
export struct GameSoundSettings
{
    bool enabled = true;
    float effectsVolume = 1.0f;       // attacks, damage, deaths, impacts
    float structureVolume = 0.6f;     // building loops, place / built / collapse
    float ambienceVolume = 0.6f;      // wind, the day and night beds, thunder
    float crowdVolume = 0.8f;         // the battle bed and the horde bed
    float interfaceVolume = 0.7f;     // the alarm, the player's own hurt sound
    int maxVoices = 24;               // one-shot voices (each spatial voice is one HRTF convolution on the audio thread)
    int maxLoops = 6;                 // building loop voices: the nearest buildings get them
    float reverbSend = 0.18f;         // share of a sound at "Full volume distance" sent to the shared reverb ("Audio/Reverb")
    float airDistance = 90.0f;        // m over which the air takes a sound's highs (its low pass falls to 1/e of 18 kHz)
    float panHeight = 0.5f;          // 0 = all sounds at ear height .. 1 = true height
    float fullVolumeDistance = 10.0f; // m from the ear: no attenuation inside
    float hearingRange = 110.0f;      // m from the ear: a cue beyond it is dropped before it costs anything
    float crowdFull = 40.0f;          // weighted combat cues per second for a full battle bed
    float battleFocus = 1.0f;         // 0 = every combat cue may sound .. 1 = fewer, nearer one-shots as the battle bed comes up
    float hordeFull = 150.0f;        // enemy units in the horde radius for a full horde bed
    float hordeRadius = 70.0f;        // m around the ear
    float fearUnits = 6.0f;           // enemy units in the horde radius (weighted by nearness) at which every animal is silent
    float fearReturn = 30.0f;         // s after the last enemy until the animals are all back
    int audition = 0;                 // "Play a sound": 0 = none, else EGameSound + 1; GameSound plays it once, flat, and sets it back to 0
    float loudnessLimit = 2.0f;      // the power sum of all playing sounds is held under this (1 = one sound at full gain)
    float loudness = 0.0f;            // live readout: that sum, before the limit
    int voicesPlaying = 0;            // live readout
    int cuesPerSecond = 0;            // live readout: cues that came in (before any limit)
    int cuesPlayed = 0;               // live readout: one-shots started in the last second
};

// THE SHIP (Ship.md): the players' flying ship, a kinematic deck that a player boards and steers from the helm.
export struct GameShipSettings
{
    bool enabled = true;              // the sandbox world spawns one next to the Base
    int type = 0;                     // EShipType the game starts with: 0 Skiff (the smallest), 1 Sloop, 2 Brig, 3 Galleon
    // FLIGHT (the drag is quadratic: a top speed)
    float thrust = 20.0f;             // m/s^2 at full throttle (reverse: a third of it)
    float throttleRate = 0.8f;      // the throttle's change per second while W / S is held
    float maxSpeed = 80.0f;           // m/s: the speed where the drag eats the full thrust
    float sideDrag = 1.2f;            // 1/s: how fast the sideways slip dies (the hull's keel)
    float brake = 5.0f;               // m/s^2: X at the helm stops the ship this hard
    float landDistance = 20.0f;       // m: it lands only on a site this near; farther sites are flown to first
    float turnRate = 60.0f;           // deg/s at full rudder
    float turnAccel = 33.0f;        // deg/s^2: the rudder's push (the hull's weight)
    float turnDrag = 1.4f;            // 1/s: the spin dies at this rate with no rudder
    // HEIGHT (Space up, Ctrl down: a fixed altitude; the ground under the hull only sets its lowest)
    float minHeight = 1.0f;          // m: the least from the hull's keel to the highest ground under and ahead of it
    float maxHeight = 500.0f;        // m of the keel over the ground: a climb stops there
    float climbRate = 22.0f;          // m/s: Space / Ctrl move the wanted altitude this fast
    float verticalStiffness = 0.5f;   // 1/s^2: the hover's spring toward the wanted altitude (low = floaty)
    float verticalDamping = 0.95f;    // 1/s: and its damping
    float maxVerticalAccel = 30.0f;   // m/s^2
    float lookAhead = 2.5f;           // s: the ground ahead along the velocity counts this far (it climbs before a hill)
    // THE SEA (Ship.md): over deep water the ship comes down and sails; rivers and lakes are fine.
    float deepWater = 8.0f;          // m: a seabed this far under the sea level (with water over it) is the sea
    float seaSpeedMult = 1.0f;      // x maxSpeed while sailing
    float freeboard = 1.0f;           // m: the deck over the water while sailing
    float seaStiffness = 2.5f;        // 1/s^2: afloat the water carries the hull - far firmer than the hover
    float seaDamping = 2.2f;          // 1/s
    float waveFollow = 1.0f;          // x the pitch and roll the waves give it (0 = flat on any sea)
    // THE LOOK (visual only; the deck tilts too, so a standing player rides it)
    float bankPerTurn = 1.5f;         // deg of roll per deg/s of turn, at full speed
    float maxBank = 30.0f;            // deg
    float pitchPerAccel = 0.8f;       // deg of pitch per m/s^2 of forward / vertical acceleration
    float maxPitch = 3.0f;            // deg
    float climbPitch = 1.0f;          // x the climb / descent path's angle the bow takes while flying forward
    float maxClimbPitch = 25.0f;      // deg
    float bobHeight = 0.25f;          // m: the slow hover bob (in the air: at sea the waves move it)
    float bobPeriod = 6.0f;           // s
    float cameraDistance = 55.0f;     // m: the camera's distance while a player steers (at least this)
};

export struct GameSettings
{
    GameShipSettings ship;
    GameSoundSettings sound;
    GameFactionSettings faction;
    GameMatchSettings match;
    GameCameraSettings camera;
    GamePlayerSettings player;
    GameStructureSettings structures;
    GameNpcSettings npc;
    GameUnitParams unitParams;
    GameStructureParams structureParams;
};

// "Game/*" (plus "HUD/Label max distance"). Order: match, camera, player, structures (+ structureParams), npc (+ unitParams).
export namespace Settings
{
    void registerGame(GameSettings& s);
}
