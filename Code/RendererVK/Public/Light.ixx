export module RendererVK:Light;

import Core;
import Core.glm;

import :Layout;

export OC_FWD_ATTACH struct PointLight : RendererVKLayout::LightInfo
{
    PointLight() = default;
    PointLight(const glm::vec3& pos, float range, const glm::vec3& color, float intensity)
    {
        this->pos = pos;
        this->radius = range;
        this->color = color * intensity;
        this->width = 0.0f; // marks this as a point light
        this->direction = glm::vec3(0.0f);
        this->rotation = 0.0f;
    }
};

export OC_FWD_ATTACH struct AreaLight : RendererVKLayout::LightInfo
{
    AreaLight() = default;
    AreaLight(const glm::vec3& pos, float range, const glm::vec3& color, float intensity, const glm::vec3& direction, float width, float height, float rotation = 0.0f)
    {
        this->pos = pos;
        this->radius = range;
        this->color = color * intensity;
        this->width = width;
        this->direction = glm::normalize(direction) * height; // height encoded in the direction's magnitude
        this->rotation = rotation;
    }
};

// A straight line of light of any length; `pos` is its centre. Lights surfaces within `lightRange` of the line (one shadow ray).
// Its air glow is drawn in closed form (Lighting.md, beam lights). The fog, GI and particles see it as a point at the centre.
export struct BeamLight : RendererVKLayout::LightInfo
{
    BeamLight() = default;
    // tipFade (m): the air glow fades out over this length toward the end the direction points at. Stored in `rotation`.
    BeamLight(const glm::vec3& pos, float lightRange, const glm::vec3& color, float intensity, const glm::vec3& direction, float beamRadius, float length,
        float tipFade = 0.0f)
    {
        this->pos = pos;
        this->radius = -lightRange; // negative marks this as a beam light
        this->color = color * intensity;
        this->width = beamRadius;
        this->direction = glm::normalize(direction) * length; // magnitude = full length
        this->rotation = glm::max(tipFade, 0.0f);
    }
};

export OC_FWD_ATTACH struct SpotLight : RendererVKLayout::LightInfo
{
    SpotLight() = default;
    SpotLight(const glm::vec3& pos, float range, const glm::vec3& color, float intensity, const glm::vec3& direction, float coneHalfAngleRad, float edgeSoftness = 0.1f)
    {
        this->pos = pos;
        this->radius = range;
        this->color = color * intensity;
        this->width = -1.0f; // negative marks this as a spot light
        this->direction = glm::normalize(direction) * glm::max(edgeSoftness, 0.001f); // cone axis; length encodes edge softness
        this->rotation = coneHalfAngleRad;
    }
};