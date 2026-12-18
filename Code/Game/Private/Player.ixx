export module Game:Player;

import Core;
import Core.glm;
import Entity;
import Force;
import Settings;
import :PlayerLocomotion;

// The player character: a physics capsule with a battery-backed shield (a ForceEmitter through its ForceComponent)
// and a health pool. Ticks run on the main thread before physics.update. Rules: Docs/Context/Game/Units.md (Player).
export class GamePlayer final
{
public:
    void spawn(const glm::vec3& pos);
    void despawn();
    // PvP: the player's Force team. Applies to a spawned or adopted capsule too.
    void setTeam(uint32 team);
    uint32 team() const { return m_team; }
    // Re-anchor the death respawn.
    void setRespawnPos(const glm::vec3& pos) { m_spawnPos = pos; }
    // Maps the respawn anchor to a free cell near it (GameMatch wires it).
    void setRespawnResolver(oc::function<glm::vec3(const glm::vec3&)> resolver) { m_respawnResolver = oc::move(resolver); }
    // CO-OP CLIENT: adopt the locally owned capsule the server spawned, instead of spawning one.
    void clientAdopt(const glm::vec3& respawnPos);
    // Sandbox world (co-op): third-person body driven by camera-relative WASD. Set before spawn.
    void setDirectControl(bool enabled) { m_directControl = enabled; }
    bool directControl() const { return m_directControl; }
    static const char* prefabPath(bool directControl)
    {
        return directControl ? "Entities/Game/playerCoop.pre" : "Entities/Game/player.pre";
    }
    // Below this world Y the capsule counts as fallen (respawn).
    void setKillFloor(float y) { m_killFloor = y; }

    // Velocity steering, sprint and jump. Windowed input only.
    void tickMovement(const glm::vec3& cameraForwardPlanar, float deltaSec);

    // RMB move order: a planar destination, forgotten on arrival.
    void setMoveTarget(const glm::vec3& worldPos) { m_moveTarget = worldPos; m_hasMoveTarget = true; }
    void clearMoveTarget() { m_hasMoveTarget = false; }
    bool hasMoveTarget() const { return m_hasMoveTarget; }
    glm::vec3 moveTarget() const { return m_moveTarget; }
    // Shield, push-out, health drain and death respawn.
    void tickShieldAndHealth(float deltaSec);
    // Direct damage. The shield battery absorbs it first; only the overflow reaches health.
    void applyDamage(float amount);
    // Regeneration near an own-team Base. Never past max.
    void heal(float amount) { m_health = glm::min(m_health + glm::max(amount, 0.0f), healthMax()); }
    // Shield battery top-up.
    void charge(float amount) { m_energy = glm::min(m_energy + glm::max(amount, 0.0f), energyMax()); }
    void drain(float amount) { m_energy = glm::max(m_energy - glm::max(amount, 0.0f), 0.0f); }
    // Scale of the energy regen this tick (0 = no regen).
    void setRegenScale(float scale) { m_regenScale = glm::clamp(scale, 0.0f, 1.0f); }
    // The ship: the deck's velocity under the player, and the controls locked while it steers.
    void setPlatform(const glm::vec3& velocity, bool on) { m_platformVel = velocity; m_onPlatform = on; }
    void setControlsLocked(bool locked) { m_controlsLocked = locked; }
    // The helm seat: the body is placed every tick at `feet` with the deck's `velocity`. A death clears it.
    void setSeat(const glm::vec3& feet, const glm::vec3& velocity);
    glm::vec3 feetPos() const; // the body's lowest point (the bottom of its shape)
    glm::vec2 moveWish() const { return m_moveWish; } // the last tick's wanted walk direction (unit, or 0): the keys or a move order
    void clearSeat() { m_seated = false; }
    bool seated() const { return m_seated; }
    float regenScale() const { return m_regenScale; }

    // Hard move (F10 load): follows the respawn teleport contract. Drops the move order.
    void teleport(const glm::vec3& pos);
    Entity* entity() const { return m_entity.get(); }
    // Detach camera: the follow camera and game input stand down; the capsule keeps simulating and takes no new orders.
    bool cameraDetached() const { return Globals::settings.game.player.detachCamera; }
    // Detach focus point: with the camera detached, the scene focus also follows the fly camera.
    bool focusDetached() const { return Globals::settings.game.player.detachFocus; }
    glm::vec3 interpolatedPos() const;
    glm::vec3 bodyPos() const;

    float health() const { return m_health; }
    float healthMax() const { return Globals::settings.game.player.healthMax; }
    // Energy is the shield resource; the field output follows its fraction.
    float energy() const { return m_energy; }
    float energyMax() const { return Globals::settings.game.player.energyMax; }
    float shieldFrac() const { return energyMax() > 0.0f ? m_energy / energyMax() : 0.0f; }
    float shieldRadius() const; // 0 = no bubble
    // Materials: server-authoritative; clients receive theirs through the snapshot game blob.
    float materials() const { return m_materials; }
    float materialsMax() const { return Globals::settings.game.player.materialsMax; }
    void setMaterials(float value) { m_materials = glm::clamp(value, 0.0f, materialsMax()); }
    float pressure() const { return m_lastPressure; }
    float density() const { return m_lastDensity; }
    bool shieldCollapsed() const { return m_shieldCollapsed; }

private:
    EntityPtr m_entity;
    glm::vec3 m_spawnPos{ 0.0f };
    oc::function<glm::vec3(const glm::vec3&)> m_respawnResolver; // anchor -> free cell (see setRespawnResolver)
    glm::vec3 m_moveTarget{ 0.0f };
    glm::vec2 m_moveWish{ 0.0f };
    bool m_hasMoveTarget = false;
    bool m_jumpWasDown = false;
    bool m_directControl = false;
    float m_killFloor = -20.0f;
    PlayerLocomotion m_locomotion; // direct control: the body yaw + strafe animation

    uint32 m_team = 0;
    float m_health = 100.0f;
    float m_energy = 100.0f;
    float m_regenScale = 1.0f;
    glm::vec3 m_platformVel{ 0.0f };
    bool m_onPlatform = false;
    bool m_controlsLocked = false;
    bool m_seated = false;
    float m_lastPressure = 0.0f;
    float m_lastDensity = 0.0f;
    float m_outputHistory[3] = { 1.5f, 1.5f, 1.5f }; // recent outputs; the push normalises by the one that produced it
    float m_graceTimer = 0.0f;      // seconds of post-spawn drain immunity (stale readbacks)
    bool m_shieldCollapsed = false; // latched at empty battery, cleared at "Reboot energy"
    float m_materials = Globals::settings.game.player.materialsMax; // carried construction stock (see materials())
};
