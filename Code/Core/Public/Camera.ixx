export module Core.Camera;

import Core.glm;
import Core.Rect;

export struct Ray
{
    glm::vec3 origin;
    glm::vec3 dir; // normalized
};

// Rewrites a glm projection's z row to reversed-Z [0,1] clip (near -> 1, far -> 0). The engine renders reversed-Z
// everywhere (depth compare Greater, clear at 0). Only the z row changes; the function is idempotent.
export inline glm::mat4 reverseZProjection(glm::mat4 proj, float nearZ, float farZ)
{
    proj[2][2] = nearZ / (farZ - nearZ);
    proj[3][2] = nearZ * farZ / (farZ - nearZ);
    return proj;
}

export OC_FWD_ATTACH struct Camera
{
public:

    Ray screenToRay(const Rect& viewport, glm::vec2 screenPos) const
    {
        const glm::vec2 size = glm::vec2(viewport.getSize());
        if (size.x <= 0.0f || size.y <= 0.0f)
            return Ray{ position, glm::vec3(0.0f, 0.0f, -1.0f) };

        const float ndcX = (screenPos.x - viewport.min.x) / size.x * 2.0f - 1.0f;
        const float ndcY = 1.0f - (screenPos.y - viewport.min.y) / size.y * 2.0f;
        const float tanHalfFov = glm::tan(glm::radians(fovDeg) * 0.5f);
        const float aspect = size.x / size.y;

        const glm::vec3 viewDir = glm::normalize(glm::vec3(ndcX * tanHalfFov * aspect, ndcY * tanHalfFov, -1.0f));
        const glm::mat4 invView = glm::inverse(viewMatrix);
        const glm::vec3 worldDir = glm::normalize(glm::vec3(invView * glm::vec4(viewDir, 0.0f)));
        return Ray{ position, worldDir };
    }

    // Picks the ground plane (y = 0) along the screen ray; a miss lands 15 m ahead of the camera.
    glm::vec3 screenToWorld(const Rect& viewport, glm::vec2 screenPos) const
    {
        const glm::vec2 size = glm::vec2(viewport.getSize());
        if (size.x <= 0.0f || size.y <= 0.0f)
            return position;

        const Ray ray = screenToRay(viewport, screenPos);
        const glm::vec3& worldDir = ray.dir;

        if (glm::abs(worldDir.y) > 1e-4f)
        {
            const float t = -position.y / worldDir.y;
            if (t > 0.0f && t < 1000.0f)
                return position + worldDir * t;
        }
        return position + worldDir * 15.0f;
    }

    // Projects a world point to viewport pixels; false when behind the camera or the viewport is degenerate.
    bool worldToScreen(const Rect& viewport, const glm::vec3& world, glm::vec2& outScreen) const
    {
        const glm::vec2 size = glm::vec2(viewport.getSize());
        if (size.x <= 0.0f || size.y <= 0.0f)
            return false;
        const glm::vec3 view = glm::vec3(viewMatrix * glm::vec4(world, 1.0f));
        if (view.z >= -1e-4f) // view space looks down -Z
            return false;
        const float tanHalfFov = glm::tan(glm::radians(fovDeg) * 0.5f);
        const float aspect = size.x / size.y;
        const float ndcX = view.x / (-view.z * tanHalfFov * aspect);
        const float ndcY = view.y / (-view.z * tanHalfFov);
        outScreen.x = viewport.min.x + (ndcX * 0.5f + 0.5f) * size.x;
        outScreen.y = viewport.min.y + (0.5f - ndcY * 0.5f) * size.y;
        return true;
    }

    glm::mat4 viewMatrix;
    glm::vec3 position;
    // VR only: play-space yaw. The renderer composes the headset pose on top of it.
    glm::quat playSpaceOrientation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    float fovDeg = 45.0f;
    float near = 0.01f;
    float far = 5000.0f;
};