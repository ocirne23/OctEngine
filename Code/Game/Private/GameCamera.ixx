export module Game:GameCamera;

import Core;
import Core.glm;
import Core.Camera;
import Settings;
import Physics;

// Top-down follow camera and third-person orbit. apply() and applyThirdPerson() overwrite the frame camera after the
// fly camera ran. Feel comes from Globals::settings.game.camera (the zoom writes its distance back there).
export class GameCamera final
{
public:
    // qeAxis: -1..1 from held Q/E keys. mouseDragDeltaX: pixels of RMB drag this frame.
    // wheelDelta: accumulated scroll (positive = zoom in).
    void apply(Camera& camera, const glm::vec3& targetPos, float deltaSec,
               float qeAxis, float mouseDragDeltaX, float wheelDelta)
    {
        GameCameraSettings& s = Globals::settings.game.camera;
        m_yawDeg += qeAxis * s.yawSpeed * deltaSec + mouseDragDeltaX * s.dragSensitivity;
        s.distance = glm::clamp(s.distance - wheelDelta * s.zoomSpeed, s.minDistance, s.maxDistance);

        const glm::vec3 look = lookDir();
        const glm::vec3 target = targetPos + glm::vec3(0.0f, s.aimHeight, 0.0f);
        const glm::vec3 eye = target - look * s.distance;
        camera.position = eye;
        camera.viewMatrix = glm::lookAt(eye, target, glm::vec3(0.0f, 1.0f, 0.0f));
    }

    // Third-person orbit around the eye point. lookDelta: relative mouse counts this frame. minDistance: the orbit is at
    // least this far out.
    void applyThirdPerson(Camera& camera, const glm::vec3& targetPos, const glm::vec2& lookDelta, float wheelDelta,
        const PhysicsBody* ignoreBody, float minDistance = 0.0f)
    {
        GameCameraSettings& s = Globals::settings.game.camera;
        m_yawDeg += glm::degrees(lookDelta.x * s.thirdSensitivity);
        m_pitchDeg = glm::clamp(m_pitchDeg - glm::degrees(lookDelta.y * s.thirdSensitivity), -80.0f, 70.0f);
        if (wheelDelta != 0.0f)
            s.thirdDistance = glm::clamp(s.thirdDistance * (wheelDelta > 0.0f ? 0.9f : 1.1f),
                s.thirdMinDistance, glm::max(s.thirdMaxDistance, s.thirdMinDistance));
        const float pitchR = glm::radians(m_pitchDeg);
        const glm::vec3 dir = glm::normalize(forwardPlanar() * std::cos(pitchR) + glm::vec3(0.0f, std::sin(pitchR), 0.0f));
        const glm::vec3 pivot = targetPos + glm::vec3(0.0f, s.thirdEyeHeight, 0.0f);
        const glm::vec3 back = -dir * glm::max(s.thirdDistance, minDistance);
        // Only the terrain pulls the eye in; other bodies do not.
        const uint64 terrain = PhysicsLayers::bit("Terrain");
        const PhysicsWorld::RayHit hit = Globals::physics.castRayClosest(pivot, back, terrain, ignoreBody);
        glm::vec3 eye = pivot + (hit.hit ? back * glm::max(hit.fraction - 0.1f, 0.0f) : back);
        if (s.thirdMinHeight > 0.0f)
        {
            constexpr float c_probeUp = 1.5f;
            const glm::vec3 down(0.0f, -(c_probeUp + s.thirdMinHeight), 0.0f);
            const PhysicsWorld::RayHit ground = Globals::physics.castRayClosest(eye + glm::vec3(0.0f, c_probeUp, 0.0f), down, terrain, ignoreBody);
            if (ground.hit)
                eye.y = glm::max(eye.y, eye.y + c_probeUp + down.y * ground.fraction + s.thirdMinHeight);
        }
        camera.position = eye;
        camera.viewMatrix = glm::lookAt(eye, eye + dir, glm::vec3(0.0f, 1.0f, 0.0f));
        camera.near = Globals::settings.freeFlyCamera.cameraNear;
        camera.far = Globals::settings.freeFlyCamera.cameraFar;
    }

    // Third person: look along dir (yaw and pitch).
    void setLookDir(const glm::vec3& dir)
    {
        setYawToward(dir);
        const float len = glm::length(dir);
        if (len > 1e-4f)
            m_pitchDeg = glm::clamp(glm::degrees(std::asin(glm::clamp(dir.y / len, -1.0f, 1.0f))), -80.0f, 70.0f);
    }

    // Points the planar forward along dir; no-op on a ~zero direction.
    void setYawToward(const glm::vec3& dir)
    {
        if (dir.x * dir.x + dir.z * dir.z > 1e-6f)
            m_yawDeg = glm::degrees(std::atan2(dir.x, -dir.z));
    }

    // Planar forward from the yaw; a pure function, safe on any thread.
    glm::vec3 forwardPlanar() const
    {
        const float yawR = glm::radians(m_yawDeg);
        return glm::vec3(std::sin(yawR), 0.0f, -std::cos(yawR));
    }

private:
    glm::vec3 lookDir() const
    {
        const float pitchR = glm::radians(Globals::settings.game.camera.pitchDeg);
        return glm::normalize(forwardPlanar() * std::cos(pitchR) - glm::vec3(0.0f, std::sin(pitchR), 0.0f));
    }

    float m_yawDeg = 0.0f;
    float m_pitchDeg = -15.0f; // third person only (+ = looking up)
};
