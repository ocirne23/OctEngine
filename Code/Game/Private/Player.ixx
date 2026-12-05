export module Game:Player;

import Core;
import Core.glm;
import Entity;
import Force;
import Settings;
import :PlayerLocomotion;

// The player character: upright physics capsule (Entities/Game/player.pre) carrying a personal
// shield ForceEmitter (via its ForceComponent) and a health pool. BATTERY MODEL: while the Energy
// battery holds any charge the shield runs at constant "Max output" - its radius squishes with
// PRESSURE alone (field equilibrium), never with the battery level, so regen refills the bar
// without regrowing the bubble. Pressure drains the battery; at empty the shield COLLAPSES
// (latched) and restarts only once regen reaches "Reboot energy". The opposing field also
// physically pushes the capsule (applied-force readback -> impulse). Health drains while the
// equilibrium radius sits below "Damage radius" AND enemy pressure is actually present.
// All ticks run on the main thread before physics.update (direct body setters sanctioned).
// The tuning is the "Game/Player" settings (Globals::settings.game.player).
export class GamePlayer final
{
public:
    void spawn(const glm::vec3& pos); // spawnAssetFile + addRootEntity; creates the territory query
    void despawn();
    // PvP: the player's Force team - the shield, projectiles and the cover check all follow it.
    // Applies to an already-spawned/adopted capsule too (the client learns its team at Welcome).
    void setTeam(uint32 team);
    uint32 team() const { return m_team; }
    // Re-anchor the death respawn (a client learns its team - and so its Base - after adopting).
    void setRespawnPos(const glm::vec3& pos) { m_spawnPos = pos; }
    // The RESOLVER the respawn runs the anchor through (GameMatch wires it): returns a FREE cell
    // near the anchor, so a player never respawns inside a building placed on the spawn spot.
    void setRespawnResolver(oc::function<glm::vec3(const glm::vec3&)> resolver) { m_respawnResolver = oc::move(resolver); }
    // CO-OP CLIENT: the server spawned our player (Component Network + setOwner) - poll-adopt the
    // locally-owned capsule instead of spawning one. Movement/shield/health then run on the SAME
    // code paths (the owner simulates; the claim stream carries the body state to the server).
    void clientAdopt(const glm::vec3& respawnPos);
    // The SANDBOX WORLD (co-op): the third-person body (playerCoop.pre, ThirdPersonAnimator) driven by camera-relative
    // WASD with the camera-locked strafe (PlayerLocomotion), at the testbed capsule's "Network/Player" speeds. Off =
    // the top-down player.pre, moved by RMB orders only. Set before spawn; clients adopt whatever the server spawned.
    void setDirectControl(bool enabled) { m_directControl = enabled; }
    bool directControl() const { return m_directControl; }
    static const char* prefabPath(bool directControl)
    {
        return directControl ? "Entities/Game/playerCoop.pre" : "Entities/Game/player.pre";
    }
    // Below this world Y the capsule counts as fallen out of the world (respawn). The flat maps keep -20; the
    // sandbox world sets it under the spawn.
    void setKillFloor(float y) { m_killFloor = y; }

    // Velocity steering + LShift sprint + Space jump off a ground raycast. Top-down: toward the standing RMB move
    // order only (WASD are grid hotkeys there). Direct control: camera-relative WASD. Windowed input only - no-ops
    // without window focus.
    void tickMovement(const glm::vec3& cameraForwardPlanar, float deltaSec);

    // RTS move order (right-click ground, or hold RMB to steer at the cursor): a planar
    // destination the capsule walks to and forgets on arrival. Set from the windowed tick,
    // consumed by tickMovement.
    void setMoveTarget(const glm::vec3& worldPos) { m_moveTarget = worldPos; m_hasMoveTarget = true; }
    void clearMoveTarget() { m_hasMoveTarget = false; }
    bool hasMoveTarget() const { return m_hasMoveTarget; }
    glm::vec3 moveTarget() const { return m_moveTarget; } // for the destination marker
    // Shield shrink/regen from the shield emitter's pressure readback, push-out impulse, health
    // drain / death respawn.
    void tickShieldAndHealth(float deltaSec);
    // DIRECT damage (enemy unit melee, routed from the server's unit sim). The SHIELD BATTERY
    // absorbs it first ("Damage absorb" energy per hp) - only the overflow, or everything while
    // the shield is collapsed, reaches health. Spawn grace applies; death resolves through
    // tickShieldAndHealth's existing respawn path.
    void applyDamage(float amount);
    // Regeneration (standing near an own-team Base). Never revives past max; dead players are
    // handled by the respawn path, so this is a plain top-up.
    void heal(float amount) { m_health = glm::min(m_health + glm::max(amount, 0.0f), healthMax()); }
    // Shield battery top-up (a medic station). The shield tick's reboot latch reopens a collapsed
    // shield once the battery passes "Reboot energy", so this needs no state of its own.
    void charge(float amount) { m_energy = glm::min(m_energy + glm::max(amount, 0.0f), energyMax()); }
    void drain(float amount) { m_energy = glm::max(m_energy - glm::max(amount, 0.0f), 0.0f); } // the staff beam's cost
    // x "Energy regen" this tick (GameMatch::updatePlayer: the sandbox world's daylight, or a light store in reach;
    // 1 elsewhere). 0 = the staff light does not come back by itself.
    void setRegenScale(float scale) { m_regenScale = glm::clamp(scale, 0.0f, 1.0f); }
    // THE SHIP (GameMatch::updatePlayer, before tickMovement): the deck's velocity under the player while it stands
    // on it (the walk is relative to it), and the controls locked while it steers the ship (WASD / Space are the ship's).
    void setPlatform(const glm::vec3& velocity, bool on) { m_platformVel = velocity; m_onPlatform = on; }
    void setControlsLocked(bool locked) { m_controlsLocked = locked; }
    // THE SEAT (the ship's helm, GameMatch::tickShip, before tickMovement): the body is PUT there every tick - its feet on
    // `feet`, the deck's `velocity` - so nothing throws it off (a hit, a unit, the ship's turn or climb); tickMovement
    // leaves it alone. Cleared, it goes on from there with the deck's velocity. A death clears it (the respawn).
    void setSeat(const glm::vec3& feet, const glm::vec3& velocity);
    void clearSeat() { m_seated = false; }
    bool seated() const { return m_seated; }
    float regenScale() const { return m_regenScale; }

    // Hard move of the capsule (F10 load). Follows the respawn TELEPORT CONTRACT: physics
    // teleport, zeroed velocity, both interpolation poses stomped and the step stamp refreshed -
    // otherwise the render mix runs backward on stepping frames. Main thread only. Drops the
    // standing move order so the capsule does not walk back to where it was.
    void teleport(const glm::vec3& pos);
    Entity* entity() const { return m_entity.get(); }
    // "Detach camera" tweak: the follow camera and ALL game mouse/hotkey input stand down and the
    // testbed fly camera takes the frame - the capsule keeps simulating (a standing move order
    // still completes), it just receives no new orders. Personal, never synced.
    bool cameraDetached() const { return Globals::settings.game.player.detachCamera; }
    // "Detach focus point" tweak: with the camera detached, ALSO move the scene focus (shadow cascades,
    // RTAO falloff, GI clipmap) to the fly camera. Off = the focus stays on the player entity, so the
    // fly camera inspects the player's lighting from anywhere. Personal, never synced.
    bool focusDetached() const { return Globals::settings.game.player.detachFocus; }
    glm::vec3 interpolatedPos() const; // render-smooth body pose for the follow camera
    glm::vec3 bodyPos() const;         // current body position (authority logic)

    float health() const { return m_health; }
    float healthMax() const { return Globals::settings.game.player.healthMax; }
    // Energy IS the shield resource: the bar drains/refills in its own units ("Energy regen/s",
    // "Energy drain/s @ pressure 1" tweaks); the emitter's field output is derived from the
    // energy fraction (full energy = "Max output").
    float energy() const { return m_energy; }
    float energyMax() const { return Globals::settings.game.player.energyMax; }
    float shieldFrac() const { return energyMax() > 0.0f ? m_energy / energyMax() : 0.0f; }
    float shieldRadius() const; // pressure-aware equilibrium radius estimate, 0 = no bubble
    // MATERIALS inventory: refilled near own-team Silos/Base, invested into nearby blueprints.
    // Server-authoritative for every player (GameMatch runs the transfers); clients receive their
    // own value through the entity snapshot's game blob (GameUnitComponent::materialsFrac).
    float materials() const { return m_materials; }
    float materialsMax() const { return Globals::settings.game.player.materialsMax; }
    void setMaterials(float value) { m_materials = glm::clamp(value, 0.0f, materialsMax()); }
    float pressure() const { return m_lastPressure; } // last readback, for the HUD (threshold tuning)
    float density() const { return m_lastDensity; }   // field density at the body (strongest team's
                                                      // field, the Density debug view's value)
    bool shieldCollapsed() const { return m_shieldCollapsed; }

private:
    EntityPtr m_entity;
    glm::vec3 m_spawnPos{ 0.0f };
    oc::function<glm::vec3(const glm::vec3&)> m_respawnResolver; // anchor -> free cell (see setRespawnResolver)
    glm::vec3 m_moveTarget{ 0.0f };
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
    float m_outputHistory[3] = { 1.5f, 1.5f, 1.5f }; // outputs of recent ticks - the applied-force
                                                     // readback is ~2 frames latent and scales with
                                                     // output, so the push normalizes by the output
                                                     // that PRODUCED it (shield-state-independent)
    float m_graceTimer = 0.0f;      // seconds of post-spawn drain immunity (stale readbacks)
    bool m_shieldCollapsed = false; // latched at empty battery, cleared at "Reboot energy"
    float m_materials = Globals::settings.game.player.materialsMax; // carried construction stock (see materials())
};
