export module File:IMeshData;

import File.fwd;

import Core;
import Core.glm;
import Core.AABB;

export OC_FWD_ATTACH class IMeshData
{
public:
    virtual ~IMeshData() = default;


    virtual const glm::vec3* getVertices() const = 0;
    virtual const glm::vec3* getNormals() const = 0;
    virtual const glm::vec3* getTangents() const = 0;
    virtual const glm::vec3* getBitangents() const = 0;
    virtual const glm::vec3* getTexCoords() const = 0;
    virtual const uint32* getIndices() const = 0;
    virtual uint32 getNumVertices() const = 0;
    virtual uint32 getNumIndices() const = 0;
    virtual uint32 getMaterialIndex() const = 0;
    virtual AABB getAABB() const = 0;
    virtual const char* getName() const = 0;

    // Skinning: per-vertex bone influences (up to 4), indices into the scene Skeleton. Default: not skinned.
    virtual bool isSkinned() const { return false; }
    virtual const glm::uvec4* getBoneIndices() const { return nullptr; }
    virtual const glm::vec4* getBoneWeights() const { return nullptr; }

    // Baked index-only LOD levels; level 0 = the first reduced level. Default: none (the renderer generates them at load).
    virtual uint32 getNumLodLevels() const { return 0; }
    virtual const uint32* getLodIndices(uint32 /*level*/, uint32& outNumIndices) const { outNumIndices = 0; return nullptr; }
    // Deviation of the level from LOD0, in mesh-local units.
    virtual float getLodError(uint32 /*level*/) const { return 0.0f; }
};