module Entity;

import Core;
import Core.glm;
import Core.Transform;
import RendererVK;
import :Entity;

bool GameWalkerComponent::walkLeg(const glm::vec3* points, uint32 count, const glm::vec3& here, float distance, glm::vec3& outPos, glm::vec3& outDir)
{
    float left = distance;
    outPos = count > 0 ? points[count - 1] : here;
    outDir = glm::vec3(0.0f);
    for (uint32 p = 1; p < count; ++p)
    {
        const glm::vec3 seg = points[p] - points[p - 1];
        const float len = glm::length(seg);
        if (left < len)
        {
            outPos = points[p - 1] + seg * (left / glm::max(len, 1e-4f));
            outDir = seg;
            return false;
        }
        left -= len;
    }
    return true;
}

void GameWalkerComponent::update(Entity& entity, float deltaSec)
{
    if (handedAlong < 0.0f)
        return;
    const float from = handedAlong;
    handedAlong = -1.0f;
    along = from + speed * deltaSec;
    glm::vec3 pos, dir;
    arrived = walkLeg(leg, legCount, entity.pos, along, pos, dir) ? 1 : 0;
    leg = nullptr; // (the game's vector may change after the pass)
    legCount = 0;
    constexpr float c_footRadius = 0.3f;
    if (const float moved = glm::distance(entity.pos, pos); moved > 0.0f && moved < 6.0f)
        Globals::rendererVK.addSnowTrack(entity.pos, pos, c_footRadius); // any thread
    entity.pos = pos;
    if (dir.x * dir.x + dir.z * dir.z > 1e-6f) // an entity's forward is -Z
        entity.rot = glm::angleAxis(std::atan2(-dir.x, -dir.z), glm::vec3(0.0f, 1.0f, 0.0f));
    stepFrom = from;
}

const GameWalkerComponent::SpawnInfo* getGameWalkerSpawnInfo(const Entity* entity)
{
    return getSpawnInfo<GameWalkerComponent>(entity);
}

void writeGameWalkerSpawnInfo(const GameWalkerComponent::SpawnInfo&, AssetNode&)
{
}
