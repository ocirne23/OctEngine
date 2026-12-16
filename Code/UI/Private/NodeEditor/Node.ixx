module;

#include "ImguiGmf.h"

export module UI:Node;

import Core;
import Core.imgui;
import :imgui_node_editor;
import :NodeDef;

namespace NodeEditor
{
#ifdef _MSC_VER
class Node;
#else
export class Node; // clang: exporting a declaration that was first declared unexported is an error
#endif

export enum EPinShape : uint8
{
    EPinShape_Flow,
    EPinShape_Circle,
    EPinShape_Square,
    EPinShape_None,
};

export enum EPinType : uint8
{
    EPinType_Input,
    EPinType_Output,
};

export enum ENodeStyle : uint8
{
    ENodeStyle_Minimal,      // First input & output pins will be on title line
    ENodeStyle_MinSeparator, // First input & output pins will be on title line the rest underneath with separator
    ENodeStyle_Full,         // All pins underneath title with separator
};

// A structural edit recorded by the Script Data in-node editor. Scene replays it on every Script Data node.
export enum class EMemberOp : uint8 { None, Add, Remove, Rename, Retype };
export struct MemberEdit
{
    EMemberOp   op = EMemberOp::None;
    int         index = -1;               // member row for Remove / Rename / Retype
    EDataType   type = EDataType::Float;   // new type for Add / Retype
    oc::string name;                      // new name for Rename
};

export struct Pin
{
    oc::string name;
    Node* node = nullptr;
    EPinType type;
    EPinShape shape;
    uint32 color;
    EDataType dataType = EDataType::Exec;
    oc::string defaultValue;          // C++ literal used for an unconnected data input
    int typeGroup = 0;                 // wildcard pins sharing a group resolve to the same concrete type
    EMutableType mutability = EMutableType::Readable; // input: required of its source; output: what it provides
    uint8 numConnections = 0;

    operator ed::PinId() const { return ed::PinId(this); }
};

export class Node
{
public:

	Node(uint32 nodeIdx) : m_nodeIdx(nodeIdx) {}
    Node& initialize(ImVec2 initialPos, oc::string name, ENodeStyle style, uint32 color);
    Node& initFromDef(ImVec2 initialPos, const NodeDef& def);
    Node& addInput(EDataType dataType, const oc::string& name, const oc::string& defaultValue);
    Node& addOutput(EDataType dataType, const oc::string& name);

    // Script Data node only: output pins are persistent members. eraseOutputPin drops one; Scene fixes its links first.
    bool isDynamic() const { return isScriptDataType(m_typeId); }
    Node& addMember(EDataType type, const oc::string& name);
    void  eraseOutputPin(int index);

    // The member edit recorded this frame (op None if none).
    MemberEdit takeMemberEdit();

    // Reroute waypoint: one input and one output pin of the carried type.
    bool isReroute() const { return isRerouteType(m_typeId); }
    Node& makeReroute(EDataType type);

    // On Event node only: its exec output pins are the user-named event entries.
    bool isEventNode() const { return isEventEntryType(m_typeId); }
    Node& addEventEntry(const oc::string& name);

    // Trigger Audio node only: its exec input pins are the entity's sound aliases (set by Scene::setAudioAliases).
    bool isTriggerAudio() const { return isTriggerAudioType(m_typeId); }
    Node& addAudioEntry(const oc::string& name);

    // Function Input/Output edit their own pins and are not synced across nodes. A Function Call remembers its (script, function).
    bool isFunctionInput() const  { return isFunctionInputType(m_typeId); }
    bool isFunctionOutput() const { return isFunctionOutputType(m_typeId); }
    bool isFunctionCall() const   { return isFunctionCallType(m_typeId); }

    const oc::string& getFunctionName() const { return m_funcName; }
    void setFunctionName(const oc::string& name) { m_funcName = name; m_name = name.empty() ? m_name : name; }
    const oc::string& getFunctionScriptPath() const { return m_funcScriptPath; }
    void setFunctionScriptPath(const oc::string& path) { m_funcScriptPath = path; }

    Node& addParam(EDataType type, const oc::string& name);  // Function Input: a typed data OUTPUT pin
    Node& addReturn(EDataType type, const oc::string& name); // Function Output: a typed data INPUT pin
    void  eraseInputPin(int index);

    Node& makeFunctionCall(const oc::vector<oc::pair<EDataType, oc::string>>& params,
                           const oc::vector<oc::pair<EDataType, oc::string>>& returns);

    // Label (comment box) caption and box size, persisted by save/load.
    bool isLabel() const { return isLabelType(m_typeId); }
    const oc::string& getLabelText() const { return m_labelText; }
    void setLabelText(const oc::string& text) { m_labelText = text; }
    ImVec2 getLabelSize() const { return m_labelSize; }
    void setLabelSize(ImVec2 size) { m_labelSize = size; }

    void update(double deltaSec, bool firstFrame);

	uint32 getNodeIdx() const { return m_nodeIdx; }
    ed::NodeId getId() const { return ed::NodeId(this); }
    operator ed::NodeId() const { return ed::NodeId(this); }

    const oc::string& getTypeId() const { return m_typeId; }
    const oc::vector<oc::unique_ptr<Pin>>& getInputPins() const { return m_inputPins; }
    const oc::vector<oc::unique_ptr<Pin>>& getOutputPins() const { return m_outputPins; }

    int getEnumSelection() const { return m_enumSelection; }
    void setEnumSelection(int selection) { m_enumSelection = selection; }

private:

	void updateDynamic(bool firstFrame);
	void updateEvent(bool firstFrame);
	void updateFunctionIO(bool firstFrame, bool inputSide);
	void updateLabel(bool firstFrame);
	void updateReroute(bool firstFrame);

	uint32 m_nodeIdx;
    ImVec2 m_initialPos;
    uint32 m_color;
    ENodeStyle m_style;
    oc::string m_name;
    oc::string m_typeId;
    int m_enumSelection = 0;             // index into the node def's enumOptions (dropdown property)
    MemberEdit m_pendingEdit;
    oc::string m_funcName;              // Function Input/Output pair share this name
    oc::string m_funcScriptPath;        // Function Call: the .scr the imported function lives in
    oc::string m_labelText = "Label";
    ImVec2 m_labelSize = ImVec2(0.0f, 0.0f);
    bool m_editingLabel = false;
    bool m_labelFocusPending = false;
    oc::vector<oc::unique_ptr<Pin>> m_inputPins;
    oc::vector<oc::unique_ptr<Pin>> m_outputPins;
};

}
