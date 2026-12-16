export module Entity:SceneAnimatorComponent;

import :Entity;
import :RenderComponent;
import :BoneModel;
import Core;
import Core.glm;
import Core.Sphere;
import Core.Transform;
import File;
import RendererVK;

// The bones and the closed-form motion that moves them (Components.md, SceneAnimator). Shared per template, immutable after finalize().
// The fixed four-limb walk is HumanoidAnimatorComponent, not this.
export struct SceneAnimRig : BoneModelRig
{
    struct Layer
    {
        oc::string name;
        // Stride layer (cyclesPerMetre > 0): phase follows distance, weight follows speed. Else timed.
        float cyclesPerMetre = 0.0f;
        float fullSpeed = 1.0f;
        float cyclesPerSecond = 1.0f;
        float weight = 1.0f;
        float fadeRate = 8.0f; // weight change per second
    };

    struct Track
    {
        glm::vec3 axis = glm::vec3(0.0f, 0.0f, 1.0f); // rotation: unit, bone-local. translation: direction * metres
        float amplitude = 0.0f;                       // rotation: radians. translation: 1
        float sinPhase = 0.0f;                        // of 2 pi * trackPhase, so a track needs no trig of its own
        float cosPhase = 1.0f;
        uint16 layer = 0;
        uint8 harmonic = 1; // 1 or 2 cycles per layer cycle
        bool translate = false;
    };

    // A bone that tracks move. Its tracks are one run: the rotations first, then the translations.
    struct Part
    {
        uint16 bone = 0;
        uint16 firstTrack = 0;
        uint16 numRotations = 0;
        uint16 numTranslations = 0;
        bool bindRotIdentity = true;
    };

    // Up to four single-rotation limbs (identity bind), evaluated in one SSE pass. Not a Part.
    struct SwingBatch
    {
        float halfAmplitude[4] = {};
        float cosPhase[4] = {};
        float sinPhase[4] = {};
        float axisX[4] = {};
        float axisY[4] = {};
        float axisZ[4] = {};
        uint16 bone[4] = {};
        uint16 layer[4] = {};
        uint8 harmonic[4] = { 1, 1, 1, 1 };
        uint8 count = 0;
        bool uniformLayer = true; // every lane reads the same layer + harmonic: broadcast, no gather
    };

    // An empty bone name leaves that limb out.
    struct WalkCycle
    {
        glm::vec3 axis = glm::vec3(0.0f, 0.0f, 1.0f);
        float legAngle = 0.61f; // radians
        float armAngle = 0.52f;
        oc::string leftLeg = "LeftLeg";
        oc::string rightLeg = "RightLeg";
        oc::string leftArm = "LeftArm";
        oc::string rightArm = "RightArm";
        oc::string bobBone;
        float bobHeight = 0.0f;
    };

    oc::vector<Layer> layers;
    oc::vector<SwingBatch> swingBatches;
    oc::vector<Part> parts; // what the batches do not cover
    oc::vector<Track> tracks;

    // Authoring (World's parse): trackPhase in 0..1 cycles, harmonic 1 or 2.
    uint32 addLayer(const Layer& layer);
    void swing(uint32 layer, const oc::string& bone, const glm::vec3& axis, float angleRadians, float trackPhase = 0.0f, uint32 harmonic = 1);
    void bob(uint32 layer, const oc::string& bone, const glm::vec3& offset, float trackPhase = 0.0f, uint32 harmonic = 2);
    void walkCycle(uint32 layer, const WalkCycle& walk);
    // After the bones and every track: resolves bone names, groups tracks into swingBatches + parts.
    void finalize(const oc::string& ownerName);

    int32 findLayer(oc::string_view name) const;

private:
    struct Pending { oc::string bone; Track track; };
    void add(uint32 layer, const oc::string& bone, Track track, float trackPhase, uint32 harmonic);
    oc::vector<Pending> m_pending;
};

// PARKED: no component id, no type bit, unknown to the Entity class. What it takes to restore: Components.md.
export struct SceneAnimatorComponent
{
    struct Bone
    {
        Transform local;     // the animated pose; starts at the rig's bind
        Transform nodeLocal; // local x the render's local transform; refreshed only when `local` changes
        RenderNode node;     // invalid = a pure joint
    };

    struct LayerState
    {
        float phase = 0.0f;         // 0..1
        float weight = 0.0f;
        float manualWeight = -1.0f; // >= 0 replaces the layer's own weight rule
        float s[2] = {};            // sin / cos of harmonic 1 / 2 at `phase`, written by advance()
        float c[2] = {};
    };

    const SceneAnimRig* rig = nullptr;
    // Inline in the entity's allocation for the usual rig.
    oc::small_vector<Bone, 6> bones;
    oc::small_vector<LayerState, 2> layers;
    // >= 0: the PARENT drives (feed()); a covered model child follows its parent's SIM LOD cadence.
    float drivenDistance = -1.0f;
    float drivenDelta = 0.0f;
    glm::vec3 lastPos = glm::vec3(0.0f); // self-driven: last position
    Transform placedWorld;               // the entity world transform of the last place()
    bool hasLastPos = false;
    bool placeDirty = true; // a bone's local changed since the last place()
    bool enabled = true;
    // A timed layer moves a standing model, so there is no rest pose: a parent feeds it every tick.
    static constexpr bool atRest = false;

    struct SpawnInfo
    {
        oc::shared_ptr<const SceneAnimRig> rig;
        AssetNode source;
        bool enabled = true;
    };

    void spawn(Entity& entity, const SpawnInfo& info, const Transform& base);
    void destroy(Entity& entity, const SpawnInfo& info);
    void update(Entity& entity, float deltaSeconds);
    // The placement tail of Entity::updateSelf: every visit, frozen or not. passMask 0 = culled.
    void place(RenderBatch& renderBatch, const Transform& world, uint32 passMask);
    void addRestBounds(const Transform& toEntity, Sphere& bounds, bool& any) const;

    // Gameplay override of a layer's weight (an attack swing, a forced idle); < 0 hands it back.
    void setLayerWeight(uint32 layer, float weight) { if (layer < layers.size()) layers[layer].manualWeight = weight; }
    int32 findLayer(oc::string_view name) const { return rig ? rig->findLayer(name) : -1; }

    // Once per parent tick, also with 0 metres (the swing fades out).
    void feed(float metres, float deltaSeconds)
    {
        drivenDistance = glm::max(drivenDistance, 0.0f) + metres;
        drivenDelta += deltaSeconds;
    }

private:
    // FALSE = no tick this frame. outDistance is in the entity's LOCAL units.
    bool beginTick(const Entity& entity, float& deltaSeconds, float& outDistance);
    // Phases and weights for one tick. FALSE = pose unchanged: no evaluation, no write.
    bool advance(float deltaSeconds, float distance);
    // In place, only the channels the part's tracks move.
    void evaluate(const SceneAnimRig::Part& part, Transform& local) const;
    void evaluateSwings(const SceneAnimRig::SwingBatch& batch);
    void refreshNodeLocal(uint32 boneIdx);
};

export void writeSceneAnimatorSpawnInfo(const SceneAnimatorComponent::SpawnInfo& info, AssetNode& out);
