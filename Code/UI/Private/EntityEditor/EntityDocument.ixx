export module UI:EntityDocument;

import Core;
import Core.Transform;
import Entity;
import File;

// Entity Editor document: one node per entity of a .pre, as plain values. Not in the world. An undo step is a copy.
export struct EntityDocNode
{
    uint64 id = 0; // stable across undo; the tree's selection and open state key on it
    oc::string name;
    Transform transform;
    bool enabled = true;
    bool global = false; // root only
    bool mover = false;  // "Mover true": the game moves it (no snow shelter); kept through a save
    bool isStatic = false; // "Static true": its plain render pieces draw as one baked mesh; kept through a save
    EEntityCullMode cullMode = EEntityCullMode::PerEntity;

    // Non-empty: a `Prefab <name>` reference. Its components and children are read-only, kept for the preview. Unpacking clears this.
    oc::string prefabRef;

    bool hasScene = false;
    bool hasRender = false;
    bool hasAnimator = false;
    bool hasPhysics = false;
    bool hasAudio = false;
    bool hasParticle = false;
    bool hasForce = false;
    bool hasLight = false;
    bool hasNetwork = false;
    bool hasGameUnit = false;
    bool hasGameStructure = false;
    bool hasGameProjectile = false;
    bool hasGameWalker = false; // carried through, no keys
    bool hasScript = false;

    RenderComponent::SpawnInfo render;
    AnimatorComponent::SpawnInfo animator;
    PhysicsComponent::SpawnInfo physics;
    AudioComponent::SpawnInfo audio;
    ParticleComponent::SpawnInfo particle;
    ForceComponent::SpawnInfo force;
    LightComponent::SpawnInfo light;
    GameUnitComponent::SpawnInfo gameUnit;
    GameStructureComponent::SpawnInfo gameStructure;
    GameProjectileComponent::SpawnInfo gameProjectile;
    ScriptComponent::SpawnInfo script;
    oc::shared_ptr<const HumanoidAnimatorComponent::SpawnInfo> humanoid; // carried through, not editable here

    oc::vector<EntityDocNode> children;

    bool isReference() const { return !prefabRef.empty(); }
};

export EntityDocNode makeDocNode(const EntitySpawnTemplate& tmpl, uint64& nextId);
export oc::string serializeEntityDoc(const EntityDocNode& root, const oc::string& id);
export EntityDocNode* findDocNode(EntityDocNode& root, uint64 id);
export EntityDocNode* findDocParent(EntityDocNode& root, uint64 id); // null for the root itself
export bool docSubtreeContains(const EntityDocNode& root, uint64 id);
export void assignDocIds(EntityDocNode& node, uint64& nextId); // new ids for the whole subtree
// What would not work at spawn: a name that resolves to nothing, a component missing what it needs. One line each, appended to `out`.
export void collectDocProblems(const EntityDocNode& node, oc::vector<oc::string>& out);
