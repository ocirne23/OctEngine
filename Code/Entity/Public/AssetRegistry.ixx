export module Entity:AssetRegistry;

import Core;
import File;
import :AssetRegistryState;

// Named assets under Assets/ (Globals::assetRegistry): ObjectContainers, clips, animator graphs and prefabs, registered by World's scan.
export class AssetRegistry final : public AssetRegistryState
{
public:

    const ObjectContainerDesc* findObjectContainer(const oc::string& name) const;
    const oc::string* findPrefab(const oc::string& name) const; // the .pre path
    void addPrefab(const oc::string& name, const oc::string& path);
    const oc::string* findClipFile(const oc::string& name) const; // the .clip path
    void addClipFile(const oc::string& name, const oc::string& path); // main thread

    // For editor pickers.
    const oc::unordered_map<oc::string, ObjectContainerDesc>& getObjectContainers() const { return m_objectContainers; }
    const oc::unordered_map<oc::string, AnimatorDesc>& getAnimators() const { return m_animators; }
    const oc::unordered_map<oc::string, oc::string>& getPrefabs() const { return m_prefabs; }
    const oc::unordered_map<oc::string, AnimationClipDesc>& getAnimationClips() const { return m_clips; } // the .anm entries
    const oc::unordered_map<oc::string, oc::string>& getClipFiles() const { return m_clipFiles; }
};

export namespace Globals
{
    AssetRegistry assetRegistry;
}
