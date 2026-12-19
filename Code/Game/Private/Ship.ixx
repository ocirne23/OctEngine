export module Game:Ship;

import Core;
import Core.glm;
import Entity;
import Physics;
import Settings;

// The ship types, smallest first. "Game/Ship" "Ship type" picks the one the game starts with (Ship.md, The ship types).
export enum class EShipType : uint8 { Skiff, Sloop, Brig, Galleon, Count };

// A ship type's deck and hull in 2 m tiles. A ship-local CELL is (floor(x / 2), floor(z / 2)); the origin is a tile corner.
// A row's tiles lie symmetric about the middle line (centreX): every row of a type has the same parity.
export struct ShipLayout
{
    // The gaps in the rail: `count` edge tiles from `first`, opening toward `out` (a unit step).
    struct Entrance { glm::ivec2 first; int count; glm::ivec2 out; };
    // A hull tier under the deck tier: `shrink` tiles in on each side; `trimBow` / `trimStern` rows left off at the ends; `height` m tall.
    struct Tier { int shrink, trimBow, trimStern; float height = 2.0f; };

    const char* name;
    const char* prefab;                 // the type's own pieces (the crystals); the hull is generated
    oc::span<const uint8> widths;       // tiles per row, bow (-Z) to stern
    oc::span<const Tier> tiers;         // under the deck tier (2 m), top down
    int keelBow = 0, keelStern = 0;     // the keel's rows: the first, and one past the last; equal = no keel
    oc::span<const Entrance> entrances;
    glm::ivec2 helm{ 0 };               // the pilot's tile: a stern rail tile (nothing but a gun builds there; never a gun on the helm)

    int rows() const { return (int)widths.size(); }
    int firstCellZ() const { return -(rows() / 2); }                   // the bow row's cell z
    float bowZ() const { return 2.0f * (float)firstCellZ(); }
    float sternZ() const { return bowZ() + 2.0f * (float)rows(); }
    float centreX() const { return (widths[0] & 1) != 0 ? 1.0f : 0.0f; } // the middle line (m)
    float halfWidth() const;                                           // m: half the widest row
    bool hasKeel() const { return keelStern > keelBow; }
    float keelDepth() const // the hull's bottom under the deck top
    {
        float d = 2.0f + (hasKeel() ? 1.0f : 0.0f);
        for (const Tier& t : tiers)
            d += t.height;
        return d;
    }
    int rowWidth(int row) const { return row >= 0 && row < rows() ? (int)widths[row] : 0; }
    int rowFirstCell(int row) const { return -((rowWidth(row) - (widths[0] & 1)) / 2); } // the row's lowest cell x
    glm::ivec2 cellMin() const;                                        // the bounding box of the deck's cells
    glm::ivec2 cellMax() const;
    bool deckCell(int cx, int cz) const;
    bool entranceCell(int cx, int cz) const;
    bool helmCell(int cx, int cz) const { return cx == helm.x && cz == helm.y; }
    // Rail bits 0 +X, 1 -X, 2 +Z, 3 -Z: the neighbour on that side is off the deck. 0 = no rail (inner tile or entrance).
    uint8 railSides(int cx, int cz) const;
    glm::vec3 helmLocal() const { return glm::vec3(2.0f * (float)helm.x + 1.0f, 0.0f, 2.0f * (float)helm.y + 1.0f); } // the pilot's stand
    // Every deck cell: fn(cx, cz).
    template <typename Fn>
    void forEachCell(Fn&& fn) const
    {
        for (int row = 0; row < rows(); ++row)
            for (int i = 0; i < rowWidth(row); ++i)
                fn(rowFirstCell(row) + i, firstCellZ() + row);
    }
};

// The players' flying ship (sandbox world, authority only): a render-only entity plus a kinematic body that players
// and units stand on. Main thread, pre-physics (GameMatch::updatePlayer). Rules: Docs/Context/Game/Ship.md.
export class GameShip final
{
public:
    // The ground under a point (the terrain collider; the fallback where there is none), for the hover.
    using GroundFn = oc::function<float(float x, float z, float fallback)>;

    struct Input
    {
        float throttle = 0.0f; // -1 (S) .. 1 (W): moves the throttle lever; 0 holds it
        float turn = 0.0f;     // -1 (D, right) .. 1 (A, left)
        float climb = 0.0f;    // -1 (Ctrl) .. 1 (Space)
        bool piloted = false;  // nobody at the helm: the lever eases back to stop
        bool brake = false;    // X: the lever goes to stop fast and the hull brakes at "Brake (m/s2)"
    };

    static const ShipLayout& layoutOf(EShipType type);
    // The current type's deck and hull (the last spawn's; the Skiff before any).
    const ShipLayout& layout() const { return *m_layout; }
    EShipType type() const { return m_type; }

    // A box of the ship's body in ship space.
    struct Box { glm::vec3 center{ 0.0f }, half{ 0.5f }; };

    void spawn(EShipType type, const glm::vec3& deckPos, float yaw);
    void despawn();
    bool exists() const { return (bool)m_entity; }
    void teleport(const glm::vec3& deckPos, float yaw); // a load: the pose, the state at rest
    // Structure boxes the body carries while flying. A change rebuilds the body.
    void setStructureBoxes(oc::span<const Box> boxes);

    // ---- Landing ----
    // A landed ship sits on the 2 m grid: a quarter-turn yaw, its centre on a tile corner, its deck top at the ground.
    // land() settles toward that pose; landed() once there; takeOff() releases to the flight.
    static int quarterTurnsOf(float yaw);                 // the nearest quarter turn (0..3) of a yaw
    static float yawOfQuarterTurns(int turns) { return (float)(turns & 3) * glm::half_pi<float>(); }
    static glm::vec3 snapCentre(const glm::vec3& pos);   // x, z to the nearest tile corner (a multiple of 2 m)
    void land(const glm::vec3& centre, int quarterTurns);
    void landAt(const glm::vec3& centre, int quarterTurns); // at once (the start, a load): no settle
    void takeOff();
    bool landed() const { return m_land == ELand::Landed; }
    bool grounded() const { return m_land != ELand::Flying; } // landed, or settling down to it
    int quarterTurns() const { return m_landTurns; }
    glm::vec3 landedPos() const { return m_landPos; } // the landed pose's deck top centre (grounded)

    void tick(float deltaSec, const Input& input, const GroundFn& ground);

    glm::vec3 position() const { return m_pos; }   // the deck top's centre
    float yaw() const { return m_yaw; }
    glm::quat rotation() const { return m_rot; }   // the full pose (yaw, pitch, bank)
    bool sailing() const { return m_sailing; }
    float speed() const { return m_forwardSpeed; } // m/s along the bow
    float throttle() const { return m_throttle; }
    float height() const { return m_clearance; }    // the keel over the highest surface under the hull (m), last tick
    glm::vec3 toWorld(const glm::vec3& local) const { return m_pos + m_rot * local; }
    glm::vec3 toLocal(const glm::vec3& world) const { return glm::inverse(m_rot) * (world - m_pos); }
    // The deck's velocity at a world point (the spin included): what a body standing there moves with.
    glm::vec3 pointVelocity(const glm::vec3& world) const;
    // Over the deck, and up to `above` m over its top (a standing capsule's centre is ~2 m up).
    bool onDeck(const glm::vec3& world, float above = 3.5f) const;

private:
    void makeBody();
    void disturbWater(const glm::vec3& deckPos, float water) const; // the hull's boxes under the water, as disturbers
    void tickGrounded(float dt, const GroundFn& ground);
    float m_travelY = 0.0f; // the settle's cruise height toward a far site
    // Drives the body to the state's pose with its velocity and spin.
    void driveBody(const glm::vec3& next, const glm::quat& nextRot, const glm::vec3& velocity, float yawRate);
    enum class ELand : uint8 { Flying, Settling, Landed };
    ELand m_land = ELand::Flying;
    glm::vec3 m_landPos{ 0.0f }; // the landed pose: the deck top's centre
    int m_landTurns = 0;
    oc::vector<Box> m_structureBoxes;

    EShipType m_type = EShipType::Skiff;
    const ShipLayout* m_layout = &layoutOf(EShipType::Skiff);
    // The type's prefab with the generated hull as its root's Render. Declared before m_entity: the entity points at it.
    oc::shared_ptr<EntitySpawnTemplate> m_template;
    EntityPtr m_entity;
    PhysicsBody m_body;
    glm::vec3 m_pos{ 0.0f };
    glm::quat m_rot{ 1.0f, 0.0f, 0.0f, 0.0f };
    glm::vec2 m_vel{ 0.0f };        // horizontal (x, z)
    float m_vy = 0.0f;
    float m_yaw = 0.0f;             // radians; the bow is -Z rotated by it about +Y
    float m_yawRate = 0.0f;         // deg/s
    float m_throttle = 0.0f;        // -0.35 .. 1
    float m_forwardSpeed = 0.0f;
    float m_altitude = 0.0f;        // the wanted deck top's world Y; the ground only lifts the ship over it, never lowers it
    float m_clearance = 0.0f;
    float m_pitch = 0.0f, m_bank = 0.0f; // deg, smoothed
    float m_time = 0.0f;
    bool m_sailing = false;
    float m_seaLeave = 0.0f;        // s off deep water while sailing
    glm::vec3 m_spin{ 0.0f };       // the body's angular velocity this tick (rad/s), for pointVelocity
    glm::vec3 m_linear{ 0.0f };     // and its linear velocity
};
