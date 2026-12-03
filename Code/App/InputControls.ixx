export module App.InputControls;

import Core;
import Core.Allocator;
import Core.Log;
import Core.Window;
import Core.SDL;
import Core.GameHud;
import Core.Frustum;
import Core.Time;
import Core.glm;
import Core.Camera;
import Settings;

import Animation;
import File;
import Input;
import UI;
import RendererVK;
import Entity;
import Script;
import Physics;
import Audio;
import Force;
import Game; // PlayerLocomotion (shared with the co-op player)

export class InputControls
{
private:

    oc::string profileDumpPath = "Local/profile.txt"; // F7 target (main's --profile-out overrides)
    ProfileReportOptions profileDumpOptions;
    double profileDumpSeconds = 5.0;  // F7: the report is the mean over this long FROM the key press (the profiler's capture)
    double profileDumpAtSec = -1.0;   // Globals::time's elapsed seconds at which a running F7 capture is written (< 0: none)

    IGizmo& gizmo; // owned by the UI; only the mode hotkeys touch it from here
    FreeFlyCameraController& cameraController;
    World& world; // spawns go through the world's API; it owns the root entity lifetimes
    oc::vector<ForceEmitter> spawnedForceEmitters; // test forcefields (keys N/M/H/B); RAII, cleared before globals die
    oc::vector<ForceQuery> spawnedForceQueries;    // territory-query test grid (key J)
    struct ForceBall // physics body carrying a forcefield: enemy bubbles knock it back (key F)
    {
        EntityPtr entity;
        ForceEmitter emitter;
    };
    oc::vector<ForceBall> forceBalls;
    KeyboardListenerHandle pKeyboardListener; // unregisters itself on destruction
    MouseListenerHandle pMouseListener;       // the wheel: third-person camera distance

    const AppControlsSettings& controls = Globals::settings.appControls; // test emitter (N/M) + player (C)

    bool gameMode = false;           // --game: the Game library owns player/camera/spawn keys - the
                                     // testbed spawn/possess keys are muted (F5/F6/gizmo modes stay)
    bool escapePressed = false;      // Esc edge, polled by main (takeEscapePressed)
    bool playerControl = false;      // key C: WASD/Space drive the player entity, camera flight paused
    bool playerJumpWasDown = false;  // Space edge detection

    // Local player capsule (single player / server): key C spawns + possesses an upright capsule body
    // (playerCapsule.pre, LockRotation), key V switches first/third person. On a network client key C
    // keeps its meaning of driving the locally-owned entity instead (see updatePlayerControl).
    EntityPtr playerEntity;
    PlayerLocomotion playerLocomotion; // its facing + strafe animation (camera-locked)
    bool playerThirdPerson = true;   // start visible; V toggles
    static constexpr float playerEyeHeight = 0.55f;   // metres above the capsule center
    float playerThirdDistance = 3.5f; // the mouse wheel zooms it while possessed in third person
    static constexpr float playerThirdMinDistance = 1.0f;
    static constexpr float playerThirdMaxDistance = 20.0f;
    static constexpr float playerSprintMult = 2.0f;   // LShift multiplier on Move speed
    // The possessed player's track in the snow (stampPlayerSnow): its feet at the last stamp, and the time it has stood.
    glm::vec3 playerSnowFeet = glm::vec3(0.0f);
    bool playerHasSnowFeet = false;
    float playerSnowIdle = 0.0f;

    oc::shared_ptr<EntitySpawnTemplate> lightTmpl; // built once, see lightTemplate()

    // ONE template for every test light: they all share an archetype (a lone Light component), and the
    // per-light values live on the component, which owns a mutable copy of the SpawnInfo. Built lazily
    // and handed to World, which keeps it alive because Entity::create only stores a raw pointer to it
    // (the same contract the Entity Editor's respawns use).
    const EntitySpawnTemplate& lightTemplate()
    {
        if (!lightTmpl)
        {
            auto info = oc::make_shared<LightComponent::SpawnInfo>();
            info->lights.emplace_back(); // placeholder; spawnLight overwrites it on the live component
            info->debugDraw = false;
            lightTmpl = oc::make_shared<EntitySpawnTemplate>();
            lightTmpl->archetype = makeEntityArchetype(uint16(1 << EComponentID_Light));
            lightTmpl->spawnInfos.push_back(oc::move(info));
            world.keepTemplateAlive(lightTmpl);
        }
        return *lightTmpl;
    }

    // Spawns a bare entity whose only component is one light, and tracks it for the clear key. The
    // component draws its own debug wireframes, so there are no proxy meshes to place any more. The
    // light's values are written onto the live component, NOT into the shared template - so these
    // entities deliberately don't serialize their light; they are debug spawns, not authoring.
    EntityPtr spawnLight(const char* name, const glm::vec3& pos, const LightComponent::LightDesc& light)
    {
        // Spawned unrotated, so the light's entity-space Direction is already the world one.
        EntityPtr entity = Entity::create(lightTemplate(), Transform(pos, 1.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)));
        entity->setName(name);
        if (LightComponent* lc = getComponent<LightComponent>(entity))
            lc->lights[0] = light;
        world.addRootEntity(entity);
        return entity;
    }

public:

    InputControls(
        IGizmo& gizmo,
        FreeFlyCameraController& cameraController,
        World& world)
        : gizmo(gizmo), cameraController(cameraController), world(world)
    {
        auto& input = Globals::input;
        pKeyboardListener = input.addKeyboardListener();
        pKeyboardListener->onKeyPressed = [this](const SDL_KeyboardEvent& evt) { handleKeyEvent(evt); };
        pKeyboardListener->onKeyReleased = [this](const SDL_KeyboardEvent& evt) { handleKeyEvent(evt); };
        pMouseListener = input.addMouseListener();
        pMouseListener->onMouseWheelMoved = [this](const SDL_MouseWheelEvent& evt)
        {
            if (!playerControl || !playerThirdPerson || gameMode || evt.y == 0.0f)
                return;
            playerThirdDistance = oc::clamp(playerThirdDistance * (evt.y > 0.0f ? 0.9f : 1.1f), // wheel up = closer
                playerThirdMinDistance, playerThirdMaxDistance);
        };
    }

    // Per-frame maintenance of the test force-balls: the emitter follows the simulated body and the
    // GPU-read-back applied force (opposing bubbles pressing on it) feeds back as a physics impulse.
    // Call after world.update (body poses synced), before forceSystem.update pushes emitter state.
    void setGameMode(bool enabled) { gameMode = enabled; }
    void setProfileDump(const oc::string& path, const ProfileReportOptions& options, double seconds) // what F7 writes
    {
        profileDumpPath = path;
        profileDumpOptions = options;
        profileDumpSeconds = seconds;
    }

    // Esc edge since the last poll (set by the key listener in EVERY mode; main routes it into the
    // game's cancel chain or the ESCAPE MENU).
    bool takeEscapePressed()
    {
        const bool pressed = escapePressed;
        escapePressed = false;
        return pressed;
    }

    // Exit-to-menu teardown: drop every held entity/force handle so the world can fully clear
    // (main clears the root list right after) and release the possessed camera.
    void resetForMenu()
    {
        playerControl = false;
        playerEntity = EntityPtr();
        forceBalls.clear();
        spawnedForceEmitters.clear();
        spawnedForceQueries.clear();
    }

    void update(float deltaSec)
    {
        ProfileScope profileScope("Input controls", EProfileCategory::App);
        if (profileDumpAtSec >= 0.0 && Globals::time.getElapsedSec() >= profileDumpAtSec)
        {
            profileDumpAtSec = -1.0;
            Globals::profiler.writeCapture(profileDumpPath, profileDumpOptions);
        }
        if (gameMode)
            return; // the Game library drives the player; no testbed force balls
        if (playerControl)
        {
            if (Globals::networkManager.role() == ENetRole::Client)
                updatePlayerControl(deltaSec);
            else
                updateLocalPlayer(deltaSec);
        }
        for (ForceBall& ball : forceBalls)
        {
            if (!ball.entity || !ball.emitter.isValid())
                continue;
            PhysicsComponent* pc = getComponent<PhysicsComponent>(ball.entity);
            if (!pc || !pc->body.isValid())
                continue;
            ball.emitter.setPosition(pc->body.getPosition() - glm::vec3(0, 1, 0)); // keep the span centered on the ball
            const glm::vec3 force = ball.emitter.getAppliedForce();
            const float pressure = ball.emitter.getPressure();
            if (glm::dot(force, force) > 1e-8f)
                pc->body.applyImpulse(force * deltaSec * 10000.0f * pressure);
        }
    }

    // Distance from the body center to the shape's lowest point, world units - grounds the jump
    // raycast for any player shape (capsule, cube, sphere).
    static float shapeBottomDistance(const Entity* entity)
    {
        const PhysicsComponent::SpawnInfo* si = getPhysicsSpawnInfo(entity);
        float d = 1.0f;
        if (si)
            switch (si->shape.type)
            {
            case EPhysicsShapeType::Box:     d = si->shape.halfExtents.y; break;
            case EPhysicsShapeType::Sphere:  d = si->shape.radius; break;
            case EPhysicsShapeType::Capsule: d = si->shape.halfHeight + si->shape.radius; break;
            default: break;
            }
        return d * getPhysicsShapeScale(entity);
    }

    // The radius of the shape's footprint, world units (a capsule's or a sphere's radius, a box's smaller half width).
    static float shapeFootRadius(const Entity* entity)
    {
        const PhysicsComponent::SpawnInfo* si = getPhysicsSpawnInfo(entity);
        float r = 0.3f;
        if (si)
            switch (si->shape.type)
            {
            case EPhysicsShapeType::Box:     r = glm::min(si->shape.halfExtents.x, si->shape.halfExtents.z); break;
            case EPhysicsShapeType::Sphere:
            case EPhysicsShapeType::Capsule: r = si->shape.radius; break;
            default: break;
            }
        return r * getPhysicsShapeScale(entity);
    }

    // THE POSSESSED PLAYER'S TRACK IN THE SNOW (Renderer::addSnowTrack), the units' rule (GameUnitComponent::tickSnow): the
    // shape's bottom swept from the last stamp to here once it moved 5 cm, a fresh dent after a jump of over 6 m (a
    // respawn, a correction), and a re-press once a second while it stands (falling snow would bury the dent). The
    // renderer drops it where no snow lies, far away, or with the feet in the air (a jump). Visual only: on a client the
    // locally-owned player, so the other peers' players press no snow here.
    // main calls it AFTER joinBeginFrameJob: the begin-frame job resets the frame's stamp list (FrameSubmission::
    // beginFrame), so a stamp added in update() - before the kick - was lost. After physics.update too: this frame's feet.
    void stampPlayerSnow(float deltaSec)
    {
        if (gameMode || !playerControl)
            return;
        Entity* player = Globals::networkManager.role() == ENetRole::Client ? findLocalNetPlayer() : playerEntity.get();
        PhysicsComponent* pc = player ? getComponent<PhysicsComponent>(player) : nullptr;
        if (!pc || !pc->body.isValid())
        {
            playerHasSnowFeet = false;
            return;
        }
        const glm::vec3 feet = pc->body.getPosition() - glm::vec3(0.0f, shapeBottomDistance(player), 0.0f);
        const float radius = 0.8f * shapeFootRadius(player);
        Renderer& renderer = Globals::rendererVK;
        if (playerHasSnowFeet)
        {
            const glm::vec3 step = feet - playerSnowFeet;
            const float stepSq = glm::dot(step, step);
            constexpr float c_minStep = 0.05f; // m
            if (stepSq < c_minStep * c_minStep)
            {
                constexpr float c_restampSeconds = 1.0f;
                playerSnowIdle += deltaSec;
                if (playerSnowIdle >= c_restampSeconds)
                {
                    playerSnowIdle -= c_restampSeconds * std::floor(playerSnowIdle / c_restampSeconds);
                    renderer.addSnowTrack(playerSnowFeet, playerSnowFeet, radius);
                }
                return;
            }
            constexpr float c_maxStep = 6.0f; // m: farther is a jump, not a walk
            if (stepSq > c_maxStep * c_maxStep)
                renderer.addSnowTrack(feet, feet, radius);
            else
                renderer.addSnowTrack(playerSnowFeet, feet, radius);
        }
        playerSnowFeet = feet;
        playerHasSnowFeet = true;
        playerSnowIdle = 0.0f;
    }

    // THE POSSESSED PLAYER MOVES THE SMOKE (Renderer::addDisturber): its body's box with the body's velocity - the air in the
    // sphere around it goes with the player. The AIR only: in the water its PhysicsComponent adds the body itself
    // (PhysicsComponent::disturbWater). The same player as stampPlayerSnow, and main calls it at the same place.
    void disturbPlayerSmoke()
    {
        if (gameMode || !playerControl)
            return;
        Entity* player = Globals::networkManager.role() == ENetRole::Client ? findLocalNetPlayer() : playerEntity.get();
        PhysicsComponent* pc = player ? getComponent<PhysicsComponent>(player) : nullptr;
        if (!pc || !pc->body.isValid())
            return;
        const float foot = shapeFootRadius(player);
        Globals::rendererVK.addDisturber(RendererVKLayout::Disturber{ .centre = pc->body.getPosition(),
            .halfExtents = glm::vec3(foot, shapeBottomDistance(player), foot), .cornerRadius = foot, .velocity = pc->body.getLinearVelocity() });
    }

    // The client's own player entity: the ONE locally-owned primary (proximity-transferred objects
    // are owned too, but they are not the player).
    Entity* findLocalNetPlayer()
    {
        for (const EntityPtr& root : world.rootEntities())
        {
            NetworkComponent* net = getComponent<NetworkComponent>(root.get());
            if (net && net->state && net->authority() == ENetAuthority::LocalOwner && !net->state->transferredOwnership)
                return root.get();
        }
        return nullptr;
    }

    // Drives every locally-owned dynamic-body entity with WASD/Space while player control (key C)
    // is on. The owning client simulates its own body - full responsiveness at any RTT: horizontal
    // velocity steering (frame-rate independent, snappy), Space jumps off a ground raycast. The
    // sampled intent lands in comp->input (streamed with the claims, mirrored server-side for
    // gameplay), and the claim stream carries the resulting body state to the server. Main thread,
    // before physics.update, so the direct body setters are the sanctioned path.
    void updatePlayerControl(float deltaSec)
    {
        if (Globals::networkManager.role() != ENetRole::Client)
            return; // only clients own entities
        Input& input = Globals::input;
        if (!input.isWindowHasFocus() || !Globals::ui.isViewportFocused())
            return;

        glm::vec3 forward = cameraController.getDirection();
        forward.y = 0.0f; // camera-relative planar movement
        const float forwardLen = glm::length(forward);
        forward = forwardLen > 1e-4f ? forward / forwardLen : glm::vec3(0.0f, 0.0f, -1.0f);
        const glm::vec3 right = glm::normalize(glm::cross(forward, glm::vec3(0.0f, 1.0f, 0.0f)));

        glm::vec3 move(0.0f);
        if (input.isKeyDown(SDL_SCANCODE_W)) move += forward;
        if (input.isKeyDown(SDL_SCANCODE_S)) move -= forward;
        if (input.isKeyDown(SDL_SCANCODE_D)) move += right;
        if (input.isKeyDown(SDL_SCANCODE_A)) move -= right;
        if (glm::dot(move, move) > 1e-8f)
            move = glm::normalize(move);
        const bool jumpDown = input.isKeyDown(SDL_SCANCODE_SPACE);
        const bool jumpPressed = jumpDown && !playerJumpWasDown;
        playerJumpWasDown = jumpDown;

        for (const EntityPtr& root : world.rootEntities())
        {
            NetworkComponent* net = getComponent<NetworkComponent>(root.get());
            if (!net || !net->state || net->authority() != ENetAuthority::LocalOwner)
                continue;
            if (net->state->transferredOwnership)
                continue; // proximity-transferred objects: our sim drives them, but they are not the player
            net->state->input.buttons = jumpDown ? NetInputButton_Jump : 0u;
            net->state->input.move = move;
            net->state->input.look = cameraController.getDirection();

            // Server reasserting itself (claims rejected): YIELD - steering against the forced
            // correction keeps the error large, breeds fresh rejections, and turns the resync into a
            // tug-of-war that only ends when the player releases the keys. Yielding lets it resolve
            // in one quick snap; records stop carrying Forced the moment claims are accepted again.
            if (net->state->client.targetFlags & NetRecFlag_Forced)
                continue;

            PhysicsComponent* pc = getComponent<PhysicsComponent>(root.get());
            if (!pc || pc->bodyType != EPhysicsBodyType::Dynamic || !pc->body.isValid())
                continue;
            glm::vec3 vel = pc->body.getLinearVelocity();
            glm::vec3 dv = glm::vec3(move.x * controls.playerMoveSpeed - vel.x, 0.0f, move.z * controls.playerMoveSpeed - vel.z);
            const float maxDv = controls.playerAccel * deltaSec;
            const float dvLen = glm::length(dv);
            if (dvLen > maxDv && dvLen > 1e-6f)
                dv *= maxDv / dvLen;
            vel.x += dv.x;
            vel.z += dv.z;
            if (jumpPressed)
            {
                // grounded = something under the shape's bottom within a small margin; the ray
                // ignores the body's own shapes so it can start inside them
                const glm::vec3 pos = pc->body.getPosition();
                const float bottom = shapeBottomDistance(root.get());
                if (Globals::physics.castRayClosest(pos, glm::vec3(0.0f, -(bottom + 0.3f), 0.0f), PhysicsLayers::All, &pc->body).hit)
                    vel.y = controls.playerJumpSpeed;
            }
            pc->body.setLinearVelocity(vel);
        }
    }

    // Drives the local player capsule (single player / server): camera-relative WASD velocity
    // steering on the upright capsule body, Space jumps off a ground raycast, LShift sprints.
    // Main thread, before physics.update, so the direct body setters are the sanctioned path.
    void updateLocalPlayer(float deltaSec)
    {
        Input& input = Globals::input;
        if (!input.isWindowHasFocus() || !Globals::ui.isViewportFocused())
            return;
        PhysicsComponent* pc = playerEntity ? getComponent<PhysicsComponent>(playerEntity.get()) : nullptr;
        if (!pc || pc->bodyType != EPhysicsBodyType::Dynamic || !pc->body.isValid())
            return;

        glm::vec3 forward = cameraController.getDirection();
        forward.y = 0.0f; // camera-relative planar movement
        const float forwardLen = glm::length(forward);
        forward = forwardLen > 1e-4f ? forward / forwardLen : glm::vec3(0.0f, 0.0f, -1.0f);
        const glm::vec3 right = glm::normalize(glm::cross(forward, glm::vec3(0.0f, 1.0f, 0.0f)));

        glm::vec3 move(0.0f);
        if (input.isKeyDown(SDL_SCANCODE_W)) move += forward;
        if (input.isKeyDown(SDL_SCANCODE_S)) move -= forward;
        if (input.isKeyDown(SDL_SCANCODE_D)) move += right;
        if (input.isKeyDown(SDL_SCANCODE_A)) move -= right;
        if (glm::dot(move, move) > 1e-8f)
            move = glm::normalize(move);
        const float speed = controls.playerMoveSpeed * (input.isKeyDown(SDL_SCANCODE_LSHIFT) ? playerSprintMult : 1.0f);

        glm::vec3 vel = pc->body.getLinearVelocity();
        glm::vec3 dv = glm::vec3(move.x * speed - vel.x, 0.0f, move.z * speed - vel.z);
        const float maxDv = controls.playerAccel * deltaSec;
        const float dvLen = glm::length(dv);
        if (dvLen > maxDv && dvLen > 1e-6f)
            dv *= maxDv / dvLen;
        vel.x += dv.x;
        vel.z += dv.z;

        const bool jumpDown = input.isKeyDown(SDL_SCANCODE_SPACE);
        if (jumpDown && !playerJumpWasDown)
        {
            // grounded = something under the capsule bottom within a small margin; the ray ignores
            // the capsule's own shapes so it can start inside them
            const float bottom = shapeBottomDistance(playerEntity.get());
            const glm::vec3 pos = pc->body.getPosition();
            if (Globals::physics.castRayClosest(pos, glm::vec3(0.0f, -(bottom + 0.3f), 0.0f), PhysicsLayers::All, &pc->body).hit)
                vel.y = controls.playerJumpSpeed;
        }
        playerJumpWasDown = jumpDown;
        pc->body.setLinearVelocity(vel);
        playerLocomotion.update(*playerEntity, vel, glm::atan(forward.x, forward.z), deltaSec);
    }

    // Key C outside a client session: spawn + possess the capsule, or hand the camera back.
    void setLocalPlayerPossessed(bool possess)
    {
        if (possess)
        {
            const glm::vec3 dir = cameraController.getDirection();
            playerEntity = world.spawnAssetFile("Entities/Debug/playerCapsule.pre",
                Transform(cameraController.getPosition() + dir * 2.0f), true);
            if (playerEntity)
                world.addRootEntity(playerEntity);
            playerLocomotion.reset(glm::atan(dir.x, dir.z));
            playerJumpWasDown = true; // swallow a Space held through the toggle
            playerHasSnowFeet = false; // a new track
        }
        else if (playerEntity)
        {
            if (PhysicsComponent* pc = getComponent<PhysicsComponent>(playerEntity.get()); pc && pc->body.isValid())
                cameraController.setPosition(pc->body.getPosition() + glm::vec3(0.0f, playerEyeHeight, 0.0f));
            world.removeRootEntity(playerEntity);
            playerEntity = EntityPtr();
        }
    }

    // Replaces the frame camera with the possessed capsule's view: first person at eye height, or a
    // third-person follow pulled in by a wall raycast. Called from main right after the fly camera
    // produced the frame camera, so everything downstream (UI picking, audio listener, renderer)
    // sees the player view. This runs before the entity pass, so getShownPosition() is the pose the
    // render mesh showed LAST frame - behind this frame's mesh by a smooth constant offset.
    void applyPlayerCamera(Camera& camera)
    {
        if (!playerControl)
            return;
        Entity* player = Globals::networkManager.role() == ENetRole::Client
            ? findLocalNetPlayer() // the client-owned primary the server spawned for us
            : playerEntity.get();
        PhysicsComponent* pc = player ? getComponent<PhysicsComponent>(player) : nullptr;
        if (!pc || !pc->body.isValid())
            return;
        const glm::vec3 pos = PhysicsComponent::getShownPosition(*player);
        const glm::vec3 dir = cameraController.getDirection();
        glm::vec3 eye = pos + glm::vec3(0.0f, playerEyeHeight, 0.0f);
        if (playerThirdPerson)
        {
            const glm::vec3 back = -dir * playerThirdDistance;
            const PhysicsWorld::RayHit hit = Globals::physics.castRayClosest(eye, back, PhysicsLayers::All, &pc->body);
            eye += hit.hit ? back * glm::max(hit.fraction - 0.1f, 0.0f) : back;
        }
        camera.position = eye;
        camera.viewMatrix = glm::lookAt(eye, eye + dir, glm::vec3(0.0f, 1.0f, 0.0f));
    }

    void handleKeyEvent(const SDL_KeyboardEvent& evt)
    {
        ScriptEventManager& scriptEvents = Globals::scriptEvents;
        Renderer& renderer = Globals::rendererVK;

        // Escape: recorded in every mode (game mode included - main gives the game's own cancel
        // chain first claim before opening the escape menu; see main.cpp)
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_ESCAPE && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN && !evt.repeat)
            escapePressed = true;

        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_W) scriptEvents.fireEvent(evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN ? "W Down" : "W Up");
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_A) scriptEvents.fireEvent(evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN ? "A Down" : "A Up");
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_S) scriptEvents.fireEvent(evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN ? "S Down" : "S Up");
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_D) scriptEvents.fireEvent(evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN ? "D Down" : "D Up");
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_LSHIFT) scriptEvents.fireEvent(evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN ? "LShift Down" : "LShift Up");
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_SPACE)  scriptEvents.fireEvent(evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN ? "Space Down" : "Space Up");

        // Hotbar slot selection: while the game HUD's hotbar is ACTIVE (visible + any slot assigned by a
        // script), keys 1..9,0 select slots 0..9 and fire the global "Hotbar Select" script event; the
        // testbed spawn keys on those scancodes are skipped via the return. With no hotbar the testbed
        // keys keep their meaning. SDL scancodes 1..9,0 are contiguous (SDL_SCANCODE_1 .. SDL_SCANCODE_0).
        // In --game mode the Game library drives the hotbar itself (grid hotkeys QWER/ASDF/ZXCV +
        // slot clicks), so the number keys stay out of it.
        if (evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN && !evt.repeat && !gameMode
            && evt.scancode >= SDL_Scancode::SDL_SCANCODE_1 && evt.scancode <= SDL_Scancode::SDL_SCANCODE_0
            && (evt.mod & SDL_KMOD_CTRL) == 0 && Globals::gameHud.isHotbarActive())
        {
            Globals::gameHud.selectSlot(int(evt.scancode) - int(SDL_Scancode::SDL_SCANCODE_1));
            scriptEvents.fireEvent("Hotbar Select"); // re-pressing the selected slot fires again ("use item")
            return;
        }

        if (evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN)
        {
            if (evt.scancode == SDL_Scancode::SDL_SCANCODE_T) gizmo.setMode(EGizmoMode::Translate);
            if (evt.scancode == SDL_Scancode::SDL_SCANCODE_R) gizmo.setMode(EGizmoMode::Rotate);
            if (evt.scancode == SDL_Scancode::SDL_SCANCODE_G) gizmo.setMode(EGizmoMode::Scale);
        }
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_F5 && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN)
            renderer.reloadShaders();
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_F6 && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN)
			Globals::scriptHost.reloadCurrentScript(); // F6: recompile + hot-reload the script the Script panel is editing
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_F7 && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN)
        {
            // F7: the text report (as --profile-after), the mean over the NEXT profileDumpSeconds: update() writes it.
            Globals::profiler.beginCapture(profileDumpOptions.perWorkerTrees);
            profileDumpAtSec = Globals::time.getElapsedSec() + profileDumpSeconds;
            Log::info(oc::format("Profiler: capturing {:.1f} s for {}", profileDumpSeconds, profileDumpPath));
        }
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_PAUSE && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN && !evt.repeat)
            Globals::time.setPaused(!Globals::time.isPaused()); // Pause/Break: freeze all simulation (also the "Time/Paused" tweak; see Time::setPaused)
        if (gameMode)
            return; // game mode: everything below is testbed spawns/possession - the Game library owns those keys
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_K && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN)
            Globals::networkManager.fireNetworkEvent("NetPing"); // K: network-event smoke test (fires on every connected instance)
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_C && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN
            && !evt.repeat && (evt.mod & SDL_KMOD_CTRL) == 0) // plain C only - Ctrl+C stays copy
        {
            // C: toggle player control - WASD/Space drive the player instead of flying the camera
            // (mouse-look stays). On a client that is the locally-owned networked entity (see
            // updatePlayerControl); otherwise a local upright capsule is spawned and possessed.
            playerControl = !playerControl;
            cameraController.setMovementEnabled(!playerControl);
            if (Globals::networkManager.role() == ENetRole::Client)
                Log::info(playerControl ? "Player control ON: WASD/Space drive your entity (C to release)"
                                        : "Player control OFF: camera flight restored");
            else
            {
                setLocalPlayerPossessed(playerControl);
                Log::info(playerControl ? "Player control ON: WASD/Space/LShift drive the capsule, V toggles first/third person (C to release)"
                                        : "Player control OFF: camera flight restored");
            }
        }
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_V && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN
            && !evt.repeat && (evt.mod & SDL_KMOD_CTRL) == 0) // plain V only - Ctrl+V stays paste
        {
            playerThirdPerson = !playerThirdPerson;
            if (playerControl)
                Log::info(playerThirdPerson ? "Player camera: third person" : "Player camera: first person");
        }
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_U && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN)
        {
            // U: runtime-spawn a networked physics cube thrown from the camera - on a server the spawn
            // replicates to every client (Spawn message + physics sync + Despawn). Clients can't author
            // server state, so it's refused there rather than spawning a local unsynced ghost.
            if (Globals::networkManager.role() == ENetRole::Client)
                Log::info("Network: U ignored on a client (spawns are server-authoritative)");
            else
            {
                const glm::vec3 dir = cameraController.getDirection();
                EntityPtr cube = world.spawnAssetFile("Entities/Debug/netPhysCube.pre", Transform(cameraController.getPosition() + dir), true);
                if (PhysicsComponent* pc = getComponent<PhysicsComponent>(cube.get()))
                    pc->body.setLinearVelocity(dir * 12.0f);
                world.addRootEntity(oc::move(cube));
            }
        }
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_L && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN)
        {
            renderer.setSunLight(-cameraController.getDirection(), glm::vec3(1.0f), 5.0f); // aim the sun along the camera forward
        }
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_X && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN
            && !evt.repeat && (evt.mod & SDL_KMOD_CTRL) == 0) // plain X only - Ctrl+X stays cut
        {
            // X: a blast in the smoke (Renderer::addSmokeBlast) where the view meets the world within 200 m, 1 m above it;
            // nothing in reach: 12 m ahead. Its size and time are the "Smoke/Debug/Debug blast" rows.
            constexpr float c_reach = 200.0f;
            // The possessed player aims from its own eye (the fly camera stands still then), past its own body.
            Entity* player = !playerControl ? nullptr : Globals::networkManager.role() == ENetRole::Client ? findLocalNetPlayer() : playerEntity.get();
            PhysicsComponent* pc = player ? getComponent<PhysicsComponent>(player) : nullptr;
            const bool fromPlayer = pc && pc->body.isValid();
            const glm::vec3 eye = fromPlayer ? pc->body.getPosition() + glm::vec3(0.0f, playerEyeHeight, 0.0f) : cameraController.getPosition();
            const glm::vec3 dir = cameraController.getDirection();
            const PhysicsWorld::RayHit hit = Globals::physics.castRayClosest(eye, dir * c_reach, PhysicsLayers::All, fromPlayer ? &pc->body : nullptr);
            const glm::vec3 at = hit.hit ? eye + dir * (c_reach * hit.fraction) + glm::vec3(0.0f, 1.0f, 0.0f) : eye + dir * 12.0f;
            const SmokeParams& smoke = Globals::settings.smoke;
            renderer.addSmokeBlast(at, smoke.debugBlastRadius, smoke.debugBlastDuration);
        }
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_2 && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN)
        {
            LightComponent::LightDesc light;
            light.range = 25.0f;
            light.color = glm::abs(glm::sphericalRand(1.0f));
            light.intensity = 50.0f;
            spawnLight("TestPointLight", cameraController.getPosition(), light);
        }
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_3 && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN)
        {
            LightComponent::LightDesc light;
            light.range = 15.0f + glm::linearRand(0.5f, 1.5f);
            light.color = glm::abs(glm::sphericalRand(1.0f));
            light.intensity = 30.0f;
            spawnLight("TestPointLight", cameraController.getPosition(), light);
        }
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_4 && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN)
        {
            LightComponent::LightDesc light;
            light.type = ELightType::Spot;
            light.direction = cameraController.getDirection();
            light.range = 12.5f;
            light.color = glm::vec3(1.0f, 0.95f, 0.8f);
            light.intensity = 20.0f;
            light.coneAngle = 25.0f;
            light.edgeSoftness = 0.25f;
            spawnLight("TestSpotLight", cameraController.getPosition(), light);
        }
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_5 && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN)
        {
            LightComponent::LightDesc light;
            light.type = ELightType::Area;
            light.direction = cameraController.getDirection(); // the quad emits along its Direction
            light.range = 10.0f;
            light.intensity = 10.0f;
            light.width = 1.0f;
            light.height = 1.0f;
            spawnLight("TestAreaLight", cameraController.getPosition(), light);
        }
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_6 && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN)
        {
            LightComponent::LightDesc light;
            light.type = ELightType::Beam;
            light.direction = cameraController.getUp(); // beam axis
            light.range = 10.0f;
            light.color = glm::vec3(1.0f, 0.9f, 0.7f);
            light.intensity = 10.0f;
            light.width = 0.1f; // beam radius
            light.length = 1.0f;
            spawnLight("TestBeamLight", cameraController.getPosition(), light);
        }
        // 8/9: throw a dynamic physics cube/sphere from the camera
        if ((evt.scancode == SDL_Scancode::SDL_SCANCODE_8 || evt.scancode == SDL_Scancode::SDL_SCANCODE_9) && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN)
        {
            const bool cube = evt.scancode == SDL_Scancode::SDL_SCANCODE_8;
            const glm::vec3 dir = cameraController.getDirection();
            const Transform spawnAt(cameraController.getPosition() + dir, 0.25f, glm::normalize(cameraController.getOrientation()));
            if (EntityPtr e = world.spawn(cube ? "physicsCube" : "physicsSphere", spawnAt))
            {
                if (PhysicsComponent* pc = getComponent<PhysicsComponent>(e))
                    pc->body.setLinearVelocity(dir * 12.0f);
                world.addRootEntity(oc::move(e));
            }
        }
        if ((evt.scancode == SDL_Scancode::SDL_SCANCODE_N)
            && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN && !evt.repeat)
        {
            const glm::vec3 dir = cameraController.getDirection();
            const AppControlsSettings& c = controls;
            const glm::vec3 pos = cameraController.getPosition() - (dir * c.reach * 0.5f);
            ForceEmitter emitter = Globals::forceSystem.createEmitter(c.team, pos, dir, c.output, c.reach, c.focus, c.distribution, c.width);
            spawnedForceEmitters.push_back(oc::move(emitter));
        }
        if ((evt.scancode == SDL_Scancode::SDL_SCANCODE_M)
            && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN && !evt.repeat)
        {
			if (spawnedForceEmitters.empty())
				return;
			ForceEmitter& emitter = spawnedForceEmitters.back();
			emitter.setOutput(controls.output);
			emitter.setReach(controls.reach);
			emitter.setFocus(controls.focus);
			emitter.setTeam(controls.team);
			emitter.setDistribution(controls.distribution);
			emitter.setWidth(controls.width);
        }
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_B && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN)
        {
            spawnedForceEmitters.clear();
            spawnedForceQueries.clear();
            forceBalls.clear();
        }
        // H: forcefield stress burst - 500 random emitters (random team/reach/focus) in a 150 m disc
        // around the camera. Press repeatedly to stack toward the 5000-emitter target; B clears.
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_H && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN)
        {
            const glm::vec3 center = cameraController.getPosition();
            for (int i = 0; i < 500; ++i)
            {
                const glm::vec2 disc = glm::diskRand(150.0f);
                const glm::vec3 pos = center + glm::vec3(disc.x, glm::linearRand(-4.0f, 12.0f), disc.y);
                const uint32 team2 = (uint32)glm::linearRand(0.0f, 3.99f);
                const float focus2 = glm::linearRand(0.0f, 1.0f) < 0.25f ? glm::linearRand(0.7f, 1.0f) : 0.5f;
                spawnedForceEmitters.push_back(Globals::forceSystem.createEmitter(team2, pos,
                    glm::sphericalRand(1.0f), glm::linearRand(0.5f, 1.5f), glm::linearRand(1.5f, 5.0f), focus2));
            }
        }
        // F: throw a physics sphere carrying a small team-1 forcefield - enemy bubbles knock it back
        // via the GPU force readback (see update()).
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_F && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN)
        {
            const glm::vec3 dir = cameraController.getDirection();
            const Transform spawnAt(cameraController.getPosition() + dir, 0.25f, glm::normalize(cameraController.getOrientation()));
            if (EntityPtr e = world.spawn("physicsSphere", spawnAt))
            {
                if (PhysicsComponent* pc = getComponent<PhysicsComponent>(e))
                    pc->body.setLinearVelocity(dir * 12.0f);
                ForceBall ball;
                // Sphere spanning pos .. pos + dir * reach: offset the emitter down so it CENTERS on the ball.
                ball.emitter = Globals::forceSystem.createEmitter(1u, spawnAt.pos - glm::vec3(0, 1, 0), glm::vec3(0, 1, 0), 1.0f, 2.0f);
                ball.entity = e;
                forceBalls.push_back(oc::move(ball));
                world.addRootEntity(oc::move(e));
            }
        }
        // J: drop an 11x11 territory-query grid at the camera's height in front of it ("Force/Debug/
        // Draw queries" colors each point by the team whose bubble contains it, grey = uncontrolled).
        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_J && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN)
        {
            const glm::vec3 center = cameraController.getPosition() + cameraController.getDirection() * 10.0f;
            for (int x = -5; x <= 5; ++x)
                for (int z = -5; z <= 5; ++z)
                    spawnedForceQueries.push_back(Globals::forceSystem.createQuery(center + glm::vec3(x * 2.0f, 0.0f, z * 2.0f)));
        }

        if (evt.scancode == SDL_Scancode::SDL_SCANCODE_7 && evt.type == SDL_EventType::SDL_EVENT_KEY_DOWN)
        {
            for (int i = 0; i < 100; ++i)
            {
                int x = 0; int y = 0;
                glm::vec3 position = glm::vec3(x * 30.0f + glm::linearRand(-11.0f, 11.0f), glm::linearRand(0.0f, 7.0f), y * 20.0f + glm::linearRand(-5.0f, 4.5f));
                LightComponent::LightDesc light;
                light.range = glm::linearRand(0.5f, 2.0f);
                light.color = glm::abs(glm::sphericalRand(1.0f));
                light.intensity = glm::linearRand(7.0f, 10.0f);
                spawnLight("TestPointLight", position, light);
            }
        }
    }
};