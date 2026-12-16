module;

#include "ImguiGmf.h"

export module UI:Scene;

import Core;

import :imgui_node_editor;
import :Node;
import :Link;
import :NodeDef;

namespace NodeEditor
{

export class Scene
{
public:

    ~Scene();
    void initialize();
    void update(double deltaSec);

    void processInteractions();
    Node& createNode();
    Node& addNodeOfType(const oc::string& typeId, ImVec2 pos);

    void newGraph();                                  // reset to a minimal default graph
    bool loadFromFile(const oc::string& path);       // rebuild graph from the //@graph metadata
    bool saveToFile(const oc::string& path);         // write generated source (code + metadata)
    oc::string generateCpp();                        // node graph -> C++ source

    const oc::string& scriptPath() const { return m_scriptPath; }
    void setScriptPath(const oc::string& path) { m_scriptPath = path; }
    bool open(const oc::string& path) { setScriptPath(path); return loadFromFile(path); } // load + make current
    bool save() { return saveToFile(m_scriptPath); }                                       // write the current file

    bool isDirty(); // graph changed since it was last loaded/saved (nodes/links/pins/positions differ)

    // Queues a copy or paste for the next update(), so a caller outside the UI frame can trigger it.
    void requestCopy() { m_pendingCopyRequest = true; }
    void requestPaste() { m_pendingPasteRequest = true; }

    // Sound aliases of the entity that owns the open script (AudioComponent). null = unknown: pins stay as loaded.
    void setAudioAliases(const oc::vector<oc::string>* aliases);

private:

    Node* findEntry(const char* nodeName) const;
    Node* findScriptData() const;
    Node* findEventEntry() const;
    void connectNodes(Node* from, int outIdx, Node* to, int inIdx);
    void resolveNodeTypes(Node* node);
    void removeNode(ed::NodeId nodeId);
    void insertReroute(Link* link, ImVec2 canvasPos);
    void deleteRerouteChain(Link* link);
    void removeMemberPin(Node* node, int index);
    void pruneIncompatibleLinks(Node* node);
    void applyMemberEdit(const MemberEdit& edit);
    void syncNewMemberNode(Node& newNode);
    void applyEventEdit(const MemberEdit& edit);
    void syncNewEventNode(Node& newNode);
    void syncTriggerAudioPins(Node& node);
    void autoConnectPending(Node& node);
    void pruneOrphanedReroute(Pin* pin);

    // ---- functions (imported subgraphs) ----
    using PinSig = oc::vector<oc::pair<EDataType, oc::string>>;

    struct FunctionRef
    {
        oc::string scriptPath;
        oc::string funcName;
        oc::string displayLabel;
    };

    void applyFunctionEdit(Node* node, const MemberEdit& edit);
    void removeInputPin(Node* node, int index);
    bool readFunctionSignature(const oc::string& path, const oc::string& funcName,
                               PinSig& params, PinSig& returns) const;
    oc::vector<FunctionRef> scanImportableFunctions() const;
    Node& importFunction(const FunctionRef& ref, ImVec2 pos);
    void emitFunctions(oc::string& code);
    bool isFunctionScript() const;

    int  indexOfNode(const Node* node) const;
    oc::string serializeGraph();

    // ---- copy/paste ----
    oc::string serializeSubset(const oc::vector<Node*>& nodes, const oc::vector<Link*>& links);
    void loadLinesIntoGraph(const oc::vector<oc::string>& lines, ImVec2 offset, oc::vector<Node*>& byIndex);
    void collectSelection(oc::vector<Node*>& nodes, oc::vector<Link*>& links) const;
    void pruneDanglingReroutes(oc::vector<Node*>& byIndex);
    void copySelectedToClipboard();
    void pasteFromClipboard(ImVec2 canvasPos);

    // ---- node context menu ----
    void duplicateSelection(ed::NodeId clickedId);
    void resetNodeToSpawnDefaults(ed::NodeId nodeId);

    ed::EditorContext* m_nodeEditorContext = nullptr;

    oc::vector<oc::unique_ptr<Node>> m_nodes;
    oc::vector<oc::unique_ptr<Link>> m_links;

    bool m_firstFrame = true;
    uint64_t m_idCounter = 1;
    oc::string m_scriptPath = "Scripts/Graph.scr";
    ImVec2 m_pendingAddPos = ImVec2(0.0f, 0.0f);
    ImVec2 m_pendingAddScreenPos = ImVec2(0.0f, 0.0f);
    Pin* m_pendingLinkPin = nullptr;
    bool m_pendingCopyRequest = false;
    bool m_pendingPasteRequest = false;

    ed::NodeId m_contextNodeId;
    ImVec2 m_nodeContextScreenPos = ImVec2(0.0f, 0.0f);

    // The baseline is captured after the first rendered frame (node positions are only valid then).
    oc::string m_baselineState;
    bool m_hasBaseline = false;

    oc::vector<FunctionRef> m_importFunctions;

    // ---- add-node popup search box ----
    char m_addNodeSearchBuf[64] = {};
    int  m_addNodeSearchSelected = 0;
    bool m_addNodeSearchWasActive = false;

    oc::vector<oc::string> m_audioAliases;
    bool m_audioAliasesKnown = false;
};

} // namespace NodeEditor
