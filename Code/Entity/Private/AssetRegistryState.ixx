export module Entity:AssetRegistryState;

import Core;
import File;
import :AnimationDescription;

export class World;
export class WorldState;

export class AssetRegistryState
{
protected:

    friend class World;
    friend class WorldState;

    void scanDirectory(const oc::string& rootDir = ".");
    void clear();
    void registerFile(const oc::string& path);
    const AnimationClipDesc* findClip(const oc::string& name) const;
    const AnimatorDesc* findAnimator(const oc::string& name) const;
    const oc::string* findRootForFile(const oc::string& fileName) const;

    oc::unordered_map<oc::string, ObjectContainerDesc> m_objectContainers;
    oc::unordered_map<oc::string, AnimationClipDesc> m_clips;
    oc::unordered_map<oc::string, oc::string> m_clipFiles;     // .clip stem -> path; wins over an .anm entry of its name
    oc::unordered_map<oc::string, AnimatorDesc> m_animators;
    oc::unordered_map<oc::string, oc::string> m_prefabs;       // name -> .pre file path
    oc::unordered_map<oc::string, oc::string> m_fileRoot;      // lowercased file name -> root entity/prefab name
};
