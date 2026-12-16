export module Settings.Physics;

import Core;
import Core.glm;

// "Physics/World", "Physics/Buoyancy", "Physics/Debug": the box3d world (PhysicsWorld).
export struct PhysicsSettings
{
    glm::vec3 gravity = glm::vec3(0.0f, -9.81f, 0.0f);
    bool paused = false;
    bool interpolate = true;
    float timeScale = 1.0f;
    int subSteps = 4;
    int stepHz = 20;
    int workerCount = 0; // 0 = not set (initialize fills it in)
    float contactHertz = 0.0f; // 0 = not set (initialize fills it in)
    float contactDamping = 50.0f;
    float contactSpeed = 0.1f;

    float waterDensity = 200.0f;   // kg/m^3
    float waterLinearDrag = 0.5f;  // 1/s

    bool debugDrawColliders = false;
    bool debugDrawJoints = false;
    bool debugDrawContacts = false;
    bool debugDrawBounds = false;
    float debugDrawRange = 64.0f; // world units
};

export namespace Settings
{
    void registerPhysics(PhysicsSettings& s);
}
