export module Entity:AnimationDescription;

import Core;
import File;

// One .anm Animation entry: a global clip name bound to a source file and track.
export struct AnimationClipDesc
{
    oc::string name;     // global clip name (referenced from a .apl's `Clip ... Anim <name>`)
    oc::string source;  // source file path, or a registered ObjectContainer name
    oc::string track;    // track within the source (empty = first kept track)
    bool loop = true;     // false = one-shot (playback clamps + holds the last frame)
    oc::string skip;     // ignore tracks whose name contains this (e.g. "TPose")
    oc::vector<oc::pair<oc::string, float>> events; // notifies: name -> normalized time (0..1)
};

// One .apl Animator graph, stored as plain data. AnimatorComponent builds the runtime objects at spawn.
export struct AnimatorDesc
{
    enum class ParamType : uint8 { Float, Bool, Trigger };
    struct Param
    {
        oc::string name;
        ParamType type = ParamType::Float;
        float floatValue = 0.0f;
        bool boolValue = false;
    };

    // A clip in this animator's library: a local name bound to a global .anm clip.
    struct ClipRef
    {
        oc::string localName; // name used by states / blend-space samples within this animator
        oc::string anmName;   // the .anm clip it resolves to
    };

    struct BlendSample { oc::string clip; float position = 0.0f; }; // clip = a local clip name
    struct BlendSpace
    {
        oc::string name;
        oc::string axisParam; // the float parameter that drives the blend axis each update
        oc::vector<BlendSample> samples;
    };

    struct Condition
    {
        enum class Op : uint8 { Greater, Less, Equal, Trigger };
        oc::string param;
        Op op = Op::Greater;
        float value = 0.0f;     // Greater / Less threshold
        bool boolValue = false; // Equal target
    };
    // Playback rate of a state, or the animator-wide default.
    struct SpeedBinding
    {
        oc::string param;     // float parameter driving playback speed (empty = none)
        float scale = 1.0f;    // multiplier on the parameter value
        bool hasConst = false; // a constant Speed was authored
        float value = 1.0f;    // constant playback speed (used when hasConst and no param)
        bool isSet() const { return !param.empty() || hasConst; }
    };

    struct State
    {
        oc::string name;
        oc::string play; // a local clip name or a blend-space name
        SpeedBinding speed;
    };
    struct Transition
    {
        oc::string from; // empty = an "any-state" transition
        oc::string to;
        oc::vector<Condition> conditions;
        float fade = 0.2f;
        float exitTime = 0.0f;
    };
    struct StateMachine
    {
        bool present = false;
        oc::string entry;
        oc::vector<State> states;
        oc::vector<Transition> transitions;
    };

    oc::string name;
    oc::vector<Param> params;
    oc::vector<ClipRef> clips;
    oc::vector<BlendSpace> blendSpaces;
    StateMachine stateMachine;
    SpeedBinding speed; // animator-wide playback speed default (states without their own Speed use this)
};

export bool toAnimationClipDesc(const AssetNode& node, AnimationClipDesc& out); // node.key must be "Animation"
export bool toAnimatorDesc(const AssetNode& node, AnimatorDesc& out);           // node.key must be "Animator"
