export module Input:FreeFlyCameraController;

import Core;
import Core.glm;
import Core.Camera;
import Settings;

import Input.fwd;
import :Input; // MouseListenerHandle

export class FreeFlyCameraController final
{
public:

    FreeFlyCameraController() {}
    FreeFlyCameraController(const FreeFlyCameraController&) = delete;

    void initialize(glm::vec3 position, glm::vec3 lookAt, glm::vec3 up = glm::vec3(0, 1, 0));
    void update(double deltaTime);
    void setSpeed(float speed) { m_settings.speed = speed; }
    void setSensitivity(float sensitivity) { m_settings.sensitivity = sensitivity; }
    void setLockToWorldUp(bool lock) { m_settings.lockToWorldUp = lock; }
    // Off = mouse-look only: the fly keys and the wheel go to whoever borrowed them.
    void setMovementEnabled(bool enabled) { m_movementEnabled = enabled; }
    // Hard reposition. The view matrix refreshes on the next update().
    void setPosition(const glm::vec3& position) { m_position = position; }
    // Reposition and re-aim (world-up-locked). Does not re-register tweaks or listeners.
    void setPose(const glm::vec3& position, const glm::vec3& lookAt);

    glm::vec3 getPosition() const { return m_position; }
    glm::vec3 getDirection() const { return m_direction; }
    glm::vec3 getUp() const { return m_up; }
    glm::mat4 getViewMatrix() const { return m_viewMatrix; }
	glm::quat getOrientation() const { return glm::quat_cast(glm::inverse(m_viewMatrix)); }

    Camera getCamera()
    {
        Camera camera;
        camera.position = m_position;
        camera.viewMatrix = m_viewMatrix;
        camera.near = m_settings.cameraNear;
        camera.far = m_settings.cameraFar;
        return camera;
    }

private:

    MouseListenerHandle m_mouseListener;

    bool m_isMouseDown = false;
    bool m_mousePosUpdated = false;
    FreeFlyCameraSettings& m_settings = Globals::settings.freeFlyCamera;
    bool m_movementEnabled = true;
    float m_boostMultiplier = 10.0f;
    float m_maxLookDelta = 150.0f; // px between two mouse events; larger deltas are dropped
    glm::vec2 m_lastMousePos;
    glm::vec3 m_position;
    glm::vec3 m_direction;
    glm::vec3 m_up;
    glm::vec3 m_worldUp = glm::vec3(0, 1, 0);
    glm::mat4 m_viewMatrix;
};
