module Entity;

import Core;
import Core.Log;
import Core.glm;
import :Component;
import :AssetRegistry;
import File;

static void writeSceneChild(Entity* child, AssetNode& sceneComp);

static void writeOverrides(Entity* entity, AssetNode& node, const oc::string& tokenName)
{
    if (entity->hasName() && entity->getName() != tokenName)
        node.set("Name", entity->getName());
    if (!entity->isEnabled())
        node.set("Enabled", false);
    if (entity->isGlobal())
        node.set("Global", true);
    if (const EntitySpawnTemplate* tmpl = entity->getSpawnTemplate(); tmpl && tmpl->mover)
        node.set("Mover", true);
    if (const EntitySpawnTemplate* tmpl = entity->getSpawnTemplate(); tmpl && tmpl->isStatic)
        node.set("Static", true);
    if (entity->getCullMode() == EEntityCullMode::RootOnly)
        node.set("CullMode", "RootOnly");
    else if (entity->getCullMode() == EEntityCullMode::None)
        node.set("CullMode", "None");
    node.set("Position", entity->pos);
    node.set("Rotation", glm::degrees(glm::eulerAngles(entity->rot)));
    node.set("Scale", entity->scale);
}

static void writeEntityBody(Entity* entity, AssetNode& node, const oc::string& tokenName)
{
    writeOverrides(entity, node, tokenName);

    for (uint16 i = 0; i < MaxInlineComponentTypes; ++i)
    {
        if (!(entity->getTypeBits() & (1 << i)))
            continue;
        const EComponentID id = EComponentID(i);

        AssetNode comp;
        comp.key = "Component";
        comp.values.emplace_back(componentTypeName(id));

        if (id == EComponentID_Render)
        {
            if (const RenderComponent::SpawnInfo* si = getRenderSpawnInfo(entity))
                writeRenderSpawnInfo(*si, comp);
        }
        else if (id == EComponentID_Animator)
        {
            if (const AnimatorComponent::SpawnInfo* ai = getAnimatorSpawnInfo(entity))
                writeAnimatorSpawnInfo(*ai, comp);
        }
        else if (id == EComponentID_Physics)
        {
            if (const PhysicsComponent::SpawnInfo* pi = getPhysicsSpawnInfo(entity))
                writePhysicsSpawnInfo(*pi, comp);
        }
        else if (id == EComponentID_Audio)
        {
            if (const AudioComponent::SpawnInfo* ai = getAudioSpawnInfo(entity))
                writeAudioSpawnInfo(*ai, comp);
        }
        else if (id == EComponentID_Particle)
        {
            if (const ParticleComponent::SpawnInfo* pi = getParticleSpawnInfo(entity))
                writeParticleSpawnInfo(*pi, comp);
        }
        else if (id == EComponentID_Force)
        {
            if (const ForceComponent::SpawnInfo* fi = getForceSpawnInfo(entity))
                writeForceSpawnInfo(*fi, comp);
        }
        else if (id == EComponentID_Light)
        {
            if (const LightComponent::SpawnInfo* li = getLightSpawnInfo(entity))
                writeLightSpawnInfo(*li, comp);
        }
        else if (id == EComponentID_GameUnit)
        {
            if (const GameUnitComponent::SpawnInfo* gi = getGameUnitSpawnInfo(entity))
                writeGameUnitSpawnInfo(*gi, comp);
        }
        else if (id == EComponentID_GameStructure)
        {
            if (const GameStructureComponent::SpawnInfo* gi = getGameStructureSpawnInfo(entity))
                writeGameStructureSpawnInfo(*gi, comp);
        }
        else if (id == EComponentID_GameProjectile)
        {
            if (const GameProjectileComponent::SpawnInfo* gi = getGameProjectileSpawnInfo(entity))
                writeGameProjectileSpawnInfo(*gi, comp);
        }
        else if (id == EComponentID_HumanoidAnimator)
        {
            if (const HumanoidAnimatorComponent::SpawnInfo* hi = getHumanoidAnimatorSpawnInfo(entity))
                writeHumanoidAnimatorSpawnInfo(*hi, comp);
        }
        else if (id == EComponentID_GameWalker)
        {
            if (const GameWalkerComponent::SpawnInfo* wi = getGameWalkerSpawnInfo(entity))
                writeGameWalkerSpawnInfo(*wi, comp);
        }
        else if (id == EComponentID_Network)
        {
            if (const NetworkComponent::SpawnInfo* ni = getNetworkSpawnInfo(entity))
                writeNetworkSpawnInfo(*ni, comp);
        }
        else if (id == EComponentID_Script)
        {
            if (const ScriptComponent::SpawnInfo* si = getScriptSpawnInfo(entity))
                writeScriptSpawnInfo(*si, comp);
        }
        else if (id == EComponentID_Scene)
        {
            if (SceneComponent* sc = getComponent<SceneComponent>(entity))
                for (const EntityPtr& child : sc->children)
                    writeSceneChild(child, comp);
            // A static bake's folded children are no entities: written back as authored.
            if (const RenderComponent::SpawnInfo* si = getRenderSpawnInfo(entity); si && si->bake)
                for (const AssetNode& folded : si->bake->foldedSources)
                    comp.children.push_back(folded);
        }

        // Scene and Network are written even when empty: Scene allows children, Network is presence only.
        if (comp.children.empty() && id != EComponentID_Scene && id != EComponentID_Network)
            continue;
        node.children.push_back(oc::move(comp));
    }
}

static void writeSceneChild(Entity* child, AssetNode& sceneComp)
{
    const oc::string& source = child->getPrefabName(); // the prefab name it spawned from, or empty if inline
    if (child->isPrefabInstance() && !source.empty() && Globals::assetRegistry.findPrefab(source))
    {
        AssetNode& node = sceneComp.addChild("Prefab");
        node.values.emplace_back(source);
        writeOverrides(child, node, source);
    }
    else
    {
        const oc::string token = child->hasName() ? oc::string(child->getName()) : oc::string("Entity");
        AssetNode& node = sceneComp.addChild("Entity");
        node.values.emplace_back(token);
        writeEntityBody(child, node, token);
    }
}

static bool keyEq(const oc::string& a, oc::string_view b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < b.size(); ++i)
        if ((a[i] | 0x20) != (b[i] | 0x20)) // ASCII lower; keys are human-authored
            return false;
    return true;
}

// Every nested `Prefab <name>` reference under `node`. A reference holds only overrides, so do not descend into it.
static void collectAssetPrefabRefs(const AssetNode& node, oc::vector<oc::string>& out)
{
    for (const AssetNode& child : node.children)
    {
        if (keyEq(child.key, "Prefab"))
            out.push_back(child.asString());
        else
            collectAssetPrefabRefs(child, out);
    }
}

// Does prefab `name` (transitively, via its on-disk file) reach `target`?
static bool prefabFileReaches(const oc::string& name, const oc::string& target, oc::unordered_set<oc::string>& visited)
{
    if (name == target)
        return true;
    if (!visited.insert(name).second)
        return false; // already explored (a cyclic graph on disk)

    const oc::string* path = Globals::assetRegistry.findPrefab(name);
    if (!path)
        return false;

    AssetNode doc;
    oc::string error;
    if (!loadAssetFile(*path, doc, error))
        return false;

    oc::vector<oc::string> refs;
    for (const AssetNode& decl : doc.children)
        if (keyEq(decl.key, "Prefab"))
            collectAssetPrefabRefs(decl, refs);

    for (const oc::string& ref : refs)
        if (prefabFileReaches(ref, target, visited))
            return true;
    return false;
}

// A prefab instance serializes as a bare reference: collect its name, descend only into inline entities.
static void collectLivePrefabRefs(Entity* entity, oc::vector<oc::string>& out)
{
    SceneComponent* sc = getComponent<SceneComponent>(entity);
    if (!sc)
        return;
    for (const EntityPtr& child : sc->children)
    {
        if (child->isPrefabInstance() && !child->getPrefabName().empty())
            out.push_back(child->getPrefabName());
        else
            collectLivePrefabRefs(child.get(), out);
    }
}

bool prefabWouldCycle(Entity* root, const oc::string& id)
{
    oc::vector<oc::string> refs;
    collectLivePrefabRefs(root, refs);

    oc::unordered_set<oc::string> visited;
    for (const oc::string& ref : refs)
        if (prefabFileReaches(ref, id, visited)) // direct (ref == id) or transitive through ref's file
            return true;
    return false;
}

oc::string serializePrefabText(Entity* root, const oc::string& id)
{
    if (!root)
        return {};

    AssetNode doc;
    AssetNode& node = doc.addChild("Prefab");
    node.values.emplace_back(id);
    writeEntityBody(root, node, id);

    return writeAssetText(doc);
}

bool savePrefab(Entity* root, const oc::string& path)
{
    if (!root)
        return false;
    const oc::string id = FileSystem::stem(path);
    if (prefabWouldCycle(root, id))
    {
        Log::warning("Prefab: refusing to save '" + id + "': it contains a prefab instance of itself (cycle)");
        return false;
    }

    if (!FileSystem::writeFileStr(path, serializePrefabText(root, id)))
        return false;

    Globals::assetRegistry.addPrefab(id, path);
    return true;
}

bool prefabTextWouldCycle(const oc::string& text, const oc::string& id)
{
    AssetNode doc;
    oc::string error;
    if (!parseAssetText(text, doc, error))
        return false;
    oc::vector<oc::string> refs;
    for (const AssetNode& decl : doc.children)
        if (keyEq(decl.key, "Prefab"))
            collectAssetPrefabRefs(decl, refs);
    oc::unordered_set<oc::string> visited;
    for (const oc::string& ref : refs)
        if (prefabFileReaches(ref, id, visited))
            return true;
    return false;
}

bool savePrefabText(const oc::string& path, const oc::string& text)
{
    const oc::string id = FileSystem::stem(path);
    if (prefabTextWouldCycle(text, id))
    {
        Log::warning("Prefab: refusing to save '" + id + "': it contains a prefab instance of itself (cycle)");
        return false;
    }
    if (!FileSystem::writeFileStr(path, text))
        return false;
    Globals::assetRegistry.addPrefab(id, path);
    return true;
}
