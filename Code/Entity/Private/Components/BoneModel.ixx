export module Entity:BoneModel;

import :Entity;
import :RenderComponent;
import Core;
import Core.glm;
import Core.Sphere;
import Core.Transform;
import Animation;
import RendererVK;

// The rigid-part bone models of SceneAnimatorComponent and HumanoidAnimatorComponent (Components.md, Bone models): a
// bone is a transform and a RenderNode inside the component, with no entity, spatial entry, visit or child list.
// Plain structs and templates, no virtuals.

// The authored bones. Shared by every instance of the template; the animators' rigs derive from it.
export struct BoneModelRig
{
    struct Bone
    {
        oc::string name;
        int32 parent = -1;                                       // -1 = the entity; parents precede children
        Transform bind;                                          // authored local transform
        oc::shared_ptr<const RenderComponent::SpawnInfo> render; // the bone's `Component Render`; null = a pure joint
        bool renderOffsetOnly = false;                           // render local transform is a pure offset (no rotation, scale 1)
    };

    oc::vector<Bone> bones;
    bool flat = true; // no bone has a parent bone
};

// Sizes `bones` to the rig and spawns the static render nodes.
export template <typename Bones>
void spawnBoneNodes(const BoneModelRig& rig, const Transform& base, Bones& bones)
{
    const uint32 numBones = (uint32)rig.bones.size();
    bones.resize(numBones);
    for (uint32 i = 0; i < numBones; ++i)
    {
        const BoneModelRig::Bone& src = rig.bones[i];
        const RenderComponent::SpawnInfo* render = src.render.get();
        if (!render || !render->container)
            continue;
        bones[i].nodeLocal = composeTransform(src.bind, render->localTransform);
        bones[i].node = render->container->spawnNodeForIdx(render->nodeIdx, composeTransform(base, bones[i].nodeLocal));
        if (bones[i].node.isValid() && render->color.x >= 0.0f)
            bones[i].node.setMaterialOverride(RenderMaterial::getOrCreateSolidColor(render->color, render->emissive));
    }
}

// Flat rig only: node transform = world x nodeLocal, `world` composed once.
export template <typename Bones>
inline void placeFlatBones(Bones& bones, const Transform& world)
{
    const BoneMath::ParentCompose compose(world);
    for (auto& bone : bones)
    {
        if (!bone.node.isValid())
            continue;
        Transform placed;
        compose.apply(bone.nodeLocal, placed);
        bone.node.setTransform(placed);
    }
}

export template <typename Bones>
inline void submitBones(RenderBatch& renderBatch, const Bones& bones, uint32 passMask)
{
    for (const auto& bone : bones)
        if (bone.node.isValid())
            renderBatch.push(bone.node, passMask); // no instance claim per bone
}

// REST-pose bounds of every bone, in toEntity's space (CullMode RootOnly).
export template <typename Bones>
void addBoneRestBounds(const BoneModelRig& rig, const Bones& bones, const Transform& toEntity, Sphere& bounds, bool& any)
{
    oc::vector<Transform> rest(rig.bones.size());
    for (size_t i = 0; i < rig.bones.size(); ++i)
    {
        const BoneModelRig::Bone& src = rig.bones[i];
        rest[i] = composeTransform(src.parent < 0 ? toEntity : rest[src.parent], src.bind);
        if (i >= bones.size() || !bones[i].node.isValid())
            continue;
        const Sphere& local = bones[i].node.getLocalBounds();
        if (!(local.radius >= 0.0f) || !std::isfinite(local.radius) || glm::any(glm::isnan(local.pos)) || glm::any(glm::isinf(local.pos)))
            continue;
        const Transform t = composeTransform(rest[i], src.render->localTransform);
        Sphere placed(t.quat * (local.pos * t.scale) + t.pos, local.radius * t.scale);
        if (any)
            bounds.combineSphere(placed);
        else
            bounds = placed;
        any = true;
    }
}
