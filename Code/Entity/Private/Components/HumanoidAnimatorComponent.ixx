export module Entity:HumanoidAnimatorComponent;

import :Entity;
import :RenderComponent;
import :BoneModel;
import Core;
import Core.glm;
import Core.Sphere;
import Core.Transform;
import File;
import RendererVK;

// The bare-minimum animator for CubeGuy: four limbs swing about local Z, driven by the distance moved (Components.md).
// configure() checks the setup once at template build; a setup that does not fit gets NO component, so the tick has no checks.
export struct HumanoidRig : BoneModelRig
{
    enum Limb : uint32 { LeftLeg, RightLeg, LeftArm, RightArm, NumLimbs };

    struct Desc
    {
        float stride = 6.0f, fullSpeed = 4.0f, fadeSeconds = 0.125f; // in the entity's local units
        float legAngle = 0.61f, armAngle = 0.52f;                    // radians
        oc::string limbs[NumLimbs] = { "LeftLeg", "RightLeg", "LeftArm", "RightArm" };
    };

    float cyclesPerUnit = 1.0f;
    float invFullSpeed = 1.0f;
    float fadeRate = 8.0f;
    // Lane i IS bone i (configure() reorders the bones). Signed half angle, |h| <= 45 degrees: +leg, -leg, -arm, +arm.
    float halfAngle[NumLimbs] = {};

    bool configure(const Desc& desc, const oc::string& ownerName); // after the bones; false = the setup does not fit
};

export struct HumanoidAnimatorComponent
{
    static constexpr EComponentID getId() { return EComponentID_HumanoidAnimator; }

    struct Bone
    {
        Transform nodeLocal; // written by the tick, read by place(); no separate pose
        RenderNode node;
    };

    const HumanoidRig* rig = nullptr;
    oc::small_vector<Bone, 6> bones; // inline: in the entity's own allocation
    float walkPhase = 0.0f;          // the whole animation state
    float walkWeight = 0.0f;
    // >= 0: the PARENT drives (feed()). A covered model child has no spatial entry, so it must follow the
    // parent's SIM LOD cadence and does nothing on a frame with no feed.
    float drivenDistance = -1.0f;
    float drivenDelta = 0.0f;
    glm::vec3 lastPos = glm::vec3(0.0f); // self-driven: last position
    Transform placedWorld;               // the entity world transform of the last place()
    bool hasLastPos = false;
    bool placeDirty = true; // a nodeLocal changed since the last place()
    bool atRest = false;    // only a distance > 0 can leave the rest pose
    bool enabled = true;

    struct SpawnInfo
    {
        oc::shared_ptr<const HumanoidRig> rig;
        AssetNode source; // the authored "Component HumanoidAnimator" node: the recipe IS the serialization
        bool enabled = true;
    };

    void spawn(Entity& entity, const SpawnInfo& info, const Transform& base);
    void destroy(Entity& entity, const SpawnInfo& info);
    void update(Entity& entity, float deltaSeconds);
    // The placement tail of Entity::updateSelf: every visit, frozen or not. passMask 0 = culled.
    void place(RenderBatch& renderBatch, const Transform& world, uint32 passMask);
    void addRestBounds(const Transform& toEntity, Sphere& bounds, bool& any) const;

    // Once per parent tick, also with 0 metres while the swing still has to fade out.
    void feed(float metres, float deltaSeconds)
    {
        drivenDistance = glm::max(drivenDistance, 0.0f) + metres;
        drivenDelta += deltaSeconds;
    }

private:
    // FALSE = no tick this frame. outDistance is in the entity's LOCAL units (a scaled model keeps its gait).
    bool beginTick(const Entity& entity, float& deltaSeconds, float& outDistance);
};

export const HumanoidAnimatorComponent::SpawnInfo* getHumanoidAnimatorSpawnInfo(const Entity* entity);
export void writeHumanoidAnimatorSpawnInfo(const HumanoidAnimatorComponent::SpawnInfo& info, AssetNode& out);
