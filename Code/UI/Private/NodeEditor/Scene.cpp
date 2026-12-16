module;

#include "ImguiGmf.h"

module UI;

import Core;
import File; // disk access goes through FileSystem
import Core.imgui;
import Core.SDL;
import :imgui_node_editor;
import :Node;
import :Link;
import :NodeDef;
import :Scene;

using namespace NodeEditor;

namespace
{
    // ---- graph traversal helpers (links store input pin in Id1, output pin in Id2) ----

    Pin* sourceOfInput(const oc::vector<oc::unique_ptr<Link>>& links, const Pin* inputPin)
    {
        for (const auto& link : links)
            if (link->getInputId().AsPointer<Pin>() == inputPin)
                return link->getOutputId().AsPointer<Pin>();
        return nullptr;
    }

    Pin* targetOfOutput(const oc::vector<oc::unique_ptr<Link>>& links, const Pin* outputPin)
    {
        for (const auto& link : links)
            if (link->getOutputId().AsPointer<Pin>() == outputPin)
                return link->getInputId().AsPointer<Pin>();
        return nullptr;
    }

    int indexOfPin(const oc::vector<oc::unique_ptr<Pin>>& pins, const Pin* pin)
    {
        for (int i = 0; i < (int)pins.size(); ++i)
            if (pins[i].get() == pin)
                return i;
        return -1;
    }

    // Follows straight through Reroute nodes for codegen.
    Pin* realSourceOfInput(const oc::vector<oc::unique_ptr<Link>>& links, const Pin* inputPin)
    {
        Pin* src = sourceOfInput(links, inputPin);
        while (src && isRerouteType(src->node->getTypeId()))
        {
            const auto& ins = src->node->getInputPins();
            src = ins.empty() ? nullptr : sourceOfInput(links, ins[0].get());
        }
        return src;
    }

    Pin* realTargetOfOutput(const oc::vector<oc::unique_ptr<Link>>& links, const Pin* outputPin)
    {
        Pin* tgt = targetOfOutput(links, outputPin);
        while (tgt && isRerouteType(tgt->node->getTypeId()))
        {
            const auto& outs = tgt->node->getOutputPins();
            tgt = outs.empty() ? nullptr : targetOfOutput(links, outs[0].get());
        }
        return tgt;
    }

    // Like realTargetOfOutput, but records each reroute passed in `chain`. Returns nullptr at a dead end or a cycle.
    Node* traceForwardThroughReroutes(const oc::vector<oc::unique_ptr<Link>>& links, Pin* outputPin, oc::vector<Node*>& chain)
    {
        Pin* current = outputPin;
        oc::set<Node*> visited;
        for (;;)
        {
            Pin* next = targetOfOutput(links, current);
            if (!next) return nullptr;
            Node* nextNode = next->node;
            if (!nextNode->isReroute())
                return nextNode;
            if (!visited.insert(nextNode).second)
                return nullptr; // cyclic reroute chain - bail out rather than loop forever
            chain.push_back(nextNode);
            if (nextNode->getOutputPins().empty())
                return nullptr;
            current = nextNode->getOutputPins()[0].get();
        }
    }

    // Adds the reroute waypoints on links between two selected nodes, so a copied connection keeps its routing.
    void addReroutesBetweenSelected(oc::set<Node*>& selected, oc::vector<Node*>& nodes, const oc::vector<oc::unique_ptr<Link>>& links)
    {
        const oc::vector<Node*> originalSelection(nodes.begin(), nodes.end());
        for (Node* node : originalSelection)
            for (const auto& outPin : node->getOutputPins())
            {
                oc::vector<Node*> chain;
                Node* landedOn = traceForwardThroughReroutes(links, outPin.get(), chain);
                if (!landedOn || chain.empty() || !selected.count(landedOn))
                    continue;
                for (Node* reroute : chain)
                    if (selected.insert(reroute).second)
                        nodes.push_back(reroute);
            }
    }

    // The Function Output reached by exec links from inputNode. This is how an Input pairs with its Output.
    Node* reachableFunctionOutput(const oc::vector<oc::unique_ptr<Link>>& links, Node* inputNode)
    {
        oc::set<Node*> visited;
        oc::vector<Node*> stack{ inputNode };
        while (!stack.empty())
        {
            Node* n = stack.back();
            stack.pop_back();
            if (!visited.insert(n).second)
                continue;
            if (n != inputNode && n->isFunctionOutput())
                return n;
            for (const auto& pin : n->getOutputPins())
                if (pin->dataType == EDataType::Exec)
                    if (Pin* tgt = realTargetOfOutput(links, pin.get()))
                        stack.push_back(tgt->node);
        }
        return nullptr;
    }

    // ---- add-node popup search ----
    char lowerChar(char c) { return (c >= 'A' && c <= 'Z') ? char(c + 32) : c; }

    // Focuses the add-node search box and starts SDL text input now. ImGui's own call lags a frame behind.
    void focusSearchBox()
    {
        ImGui::SetKeyboardFocusHere();
        SDL_StartTextInput(SDL_GetKeyboardFocus());
    }

    bool containsCI(oc::string_view haystack, oc::string_view needle)
    {
        if (needle.empty()) return true;
        if (needle.size() > haystack.size()) return false;
        for (size_t i = 0; i + needle.size() <= haystack.size(); ++i)
        {
            bool ok = true;
            for (size_t j = 0; j < needle.size() && ok; ++j)
                ok = lowerChar(haystack[i + j]) == lowerChar(needle[j]);
            if (ok) return true;
        }
        return false;
    }

    // Letter or digit key to ASCII. Rebuilds the keystroke that opens the search box, which SDL sends no text for.
    char charForTypingKey(ImGuiKey key, bool shift)
    {
        if (key >= ImGuiKey_A && key <= ImGuiKey_Z)
            return char((shift ? 'A' : 'a') + (key - ImGuiKey_A));
        if (key >= ImGuiKey_0 && key <= ImGuiKey_9)
            return char('0' + (key - ImGuiKey_0));
        return 0;
    }

    oc::vector<oc::string> splitLines(const oc::string& text)
    {
        oc::vector<oc::string> lines;
        size_t pos = 0;
        while (pos <= text.size())
        {
            const size_t nl = text.find('\n', pos);
            if (nl == oc::string::npos) { lines.push_back(text.substr(pos)); break; }
            lines.push_back(text.substr(pos, nl - pos));
            pos = nl + 1;
        }
        return lines;
    }

    // ---- function codegen naming ----
    // Named <fileStem>_<funcName>. The stem keeps same-named functions from different files apart.
    oc::string sanitizeIdent(const oc::string& in)
    {
        oc::string out;
        for (char c : in)
        {
            const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
            out += ok ? c : '_';
        }
        if (out.empty() || (out[0] >= '0' && out[0] <= '9'))
            out = "_" + out;
        return out;
    }

    oc::string pathStem(const oc::string& path)
    {
        const size_t slash = path.find_last_of("/\\");
        const size_t start = (slash == oc::string::npos) ? 0 : slash + 1;
        size_t dot = path.find_last_of('.');
        if (dot == oc::string::npos || dot < start) dot = path.size();
        return path.substr(start, dot - start);
    }

    oc::string funcCppName(const oc::string& scriptPath, const oc::string& funcName)
    {
        return sanitizeIdent(pathStem(scriptPath) + "_" + funcName);
    }

    // Splits a hoisted output into its declaration and its reference. Returns false when there is no hoist.
    bool hoistParts(const Pin* outPin, oc::string& decl, oc::string& ref)
    {
        decl.clear(); ref.clear();
        const NodeDef* def = findNodeDef(outPin->node->getTypeId());
        if (!def) return false;
        const int outIdx = indexOfPin(outPin->node->getOutputPins(), outPin);
        if (outIdx < 0 || outIdx >= (int)def->outputs.size()) return false;
        const oc::string& e = def->outputs[outIdx].expr;

        if (const auto hp = e.find(HOIST); hp != oc::string::npos)
        {
            decl = e.substr(0, hp);
            ref  = e.substr(hp + 1);
            return true;
        }
        if (!e.empty())
            if (const auto hp = def->emit.find(HOIST); hp != oc::string::npos)
            {
                decl = def->emit.substr(0, hp);
                ref  = e;
                return true;
            }
        return false;
    }

    // Exec links only to exec. Mutability must cover what the input needs; a wildcard accepts any type.
    bool pinsCompatible(const Pin* input, const Pin* output)
    {
        if (input->dataType == EDataType::Exec || output->dataType == EDataType::Exec)
            return input->dataType == EDataType::Exec && output->dataType == EDataType::Exec && output->numConnections == 0;

        if ((mutableBits(input->mutability) & ~mutableBits(output->mutability)) != 0)
            return false;

        const bool inputWild = input->typeGroup != 0 && input->dataType == EDataType::Wildcard;
        const bool outputWild = output->typeGroup != 0 && output->dataType == EDataType::Wildcard;
        if (inputWild || outputWild)
            return true;
        return input->dataType == output->dataType;
    }

    // ---- code generation ----
    // Exec and data recursion use separate stacks: a data feed into a downstream node is not a cycle.

    using HoistMap = oc::map<const Pin*, oc::string>; // HOIST output pin -> variable name it resolves to

    struct Codegen
    {
        const oc::vector<oc::unique_ptr<Link>>& links;
        oc::string         globalDecls;
        oc::set<oc::string> globalDeclared;
    };

    oc::string emitDataExpr(Codegen& cg, const Pin* inputPin, oc::set<const Node*>& dataStack, const HoistMap& hoist);
    // enteredPin: the exec input the flow arrived through. Only Trigger Audio uses it.
    oc::string emitExecChain(Codegen& cg, Node* node, oc::set<const Node*>& execStack, const Pin* enteredPin = nullptr);
    oc::string expandOutput(Codegen& cg, const Pin* outPin, oc::set<const Node*>& dataStack, const HoistMap& hoist);

	void appendNodeIdx(Codegen& cg, oc::string& out, Node* node)
	{
        out += oc::to_string(node->getNodeIdx());
    }

    void appendEnumToken(Codegen& cg, oc::string& out, Node* node)
    {
        const NodeDef* def = findNodeDef(node->getTypeId());
        const int sel = node->getEnumSelection();
        if (def && sel >= 0 && sel < (int)def->enumTokens.size())
            out += def->enumTokens[sel];
    }

    oc::string inputExpr(Codegen& cg, Node* node, int idx, oc::set<const Node*>& dataStack, const HoistMap& hoist)
    {
        const auto& inputs = node->getInputPins();
        return (idx >= 0 && idx < (int)inputs.size()) ? emitDataExpr(cg, inputs[idx].get(), dataStack, hoist) : "0";
    }

    oc::string substituteData(Codegen& cg, const oc::string& tmpl, Node* node, oc::set<const Node*>& dataStack, const HoistMap& hoist)
    {
        oc::string out;
        for (size_t i = 0; i < tmpl.size();)
        {
            const char c = tmpl[i];
            if (c == '$' && i + 1 < tmpl.size() && tmpl[i + 1] >= '0' && tmpl[i + 1] <= '9')
            {
                int idx = 0; size_t j = i + 1;
                while (j < tmpl.size() && tmpl[j] >= '0' && tmpl[j] <= '9') { idx = idx * 10 + (tmpl[j] - '0'); ++j; }
                out += inputExpr(cg, node, idx, dataStack, hoist);
                i = j;
            }
            else if (c == '@') { appendNodeIdx(cg, out, node); ++i; }
            else if (c == ENUM_TOKEN) { appendEnumToken(cg, out, node); ++i; }
            else { out += c; ++i; }
        }
        return out;
    }

    oc::string substituteExec(Codegen& cg, const oc::string& tmpl, Node* node, oc::set<const Node*>& execStack, const HoistMap& hoist)
    {
        oc::string out;
        for (size_t i = 0; i < tmpl.size();)
        {
            const char c = tmpl[i];
            if ((c == '$' || c == '#') && i + 1 < tmpl.size() && tmpl[i + 1] >= '0' && tmpl[i + 1] <= '9')
            {
                int idx = 0; size_t j = i + 1;
                while (j < tmpl.size() && tmpl[j] >= '0' && tmpl[j] <= '9') { idx = idx * 10 + (tmpl[j] - '0'); ++j; }
                if (c == '$')
                {
                    oc::set<const Node*> dataStack;
                    out += inputExpr(cg, node, idx, dataStack, hoist);
                }
                else
                {
                    const auto& outputs = node->getOutputPins();
                    Pin* tgt = (idx >= 0 && idx < (int)outputs.size()) ? realTargetOfOutput(cg.links, outputs[idx].get()) : nullptr;
                    out += tgt ? emitExecChain(cg, tgt->node, execStack, tgt) : oc::string();
                }
                i = j;
            }
            else if (c == '@') { appendNodeIdx(cg, out, node); ++i; }
			else if (c == ENUM_TOKEN) { appendEnumToken(cg, out, node); ++i; }
            else if (c == '?' && i + 1 < tmpl.size() && tmpl[i + 1] >= '0' && tmpl[i + 1] <= '9')
            {
                int idx = 0; size_t j = i + 1;
                while (j < tmpl.size() && tmpl[j] >= '0' && tmpl[j] <= '9') { idx = idx * 10 + (tmpl[j] - '0'); ++j; }
                if (j < tmpl.size() && tmpl[j] == '{')
                {
                    int depth = 1; size_t k = j + 1;
                    for (; k < tmpl.size() && depth > 0; ++k)
                    {
                        if (tmpl[k] == '{') ++depth;
                        else if (tmpl[k] == '}') { if (--depth == 0) break; }
                    }
                    const oc::string block = tmpl.substr(j + 1, k - (j + 1));
                    const auto& inputs = node->getInputPins();
                    const Pin* in = (idx >= 0 && idx < (int)inputs.size()) ? inputs[idx].get() : nullptr;
                    if (in && realSourceOfInput(cg.links, in))
                        out += substituteExec(cg, block, node, execStack, hoist);
                    i = (k < tmpl.size()) ? k + 1 : k;
                }
                else { out += c; ++i; }
            }
            else { out += c; ++i; }
        }
        return out;
    }

    oc::string expandOutput(Codegen& cg, const Pin* outPin, oc::set<const Node*>& dataStack, const HoistMap& hoist)
    {
        Node* node = outPin->node;
        if (isScriptDataType(node->getTypeId()))
            return "data->" + outPin->name;
        if (isFunctionInputType(node->getTypeId()))
        {
            const int o = indexOfPin(node->getOutputPins(), outPin);
            return "param" + oc::to_string(o - 1);
        }
        if (isFunctionCallType(node->getTypeId()))
        {
            const int o = indexOfPin(node->getOutputPins(), outPin);
            return "fret" + oc::to_string(node->getNodeIdx()) + "_" + oc::to_string(o - 1);
        }

        const NodeDef* def = findNodeDef(node->getTypeId());
        if (!def || dataStack.count(node))
            return "0";

        const int outIdx = indexOfPin(node->getOutputPins(), outPin);
        oc::string tmpl;
        if (outIdx >= 0 && outIdx < (int)def->outputs.size() && !def->outputs[outIdx].expr.empty())
        {
            const oc::string& e = def->outputs[outIdx].expr;
            const auto hp = e.find(HOIST);
            tmpl = (hp == oc::string::npos) ? e : e.substr(hp + 1);
        }
        else
            tmpl = def->emit;
        if (tmpl.empty())
            return "0";

        dataStack.insert(node);
        oc::string result = substituteData(cg, tmpl, node, dataStack, hoist);
        dataStack.erase(node);
        return result;
    }

    // Wraps raw String text in a C++ string literal, escaping backslashes and quotes.
    oc::string quoteStringLiteral(const oc::string& raw)
    {
        oc::string out = "\"";
        for (char c : raw)
        {
            if (c == '\\' || c == '"') out += '\\';
            out += c;
        }
        out += '"';
        return out;
    }

    oc::string emitDataExpr(Codegen& cg, const Pin* inputPin, oc::set<const Node*>& dataStack, const HoistMap& hoist)
    {
        Pin* src = realSourceOfInput(cg.links, inputPin);
        if (!src)
        {
            const oc::string& lit = isDefaultToken(inputPin->defaultValue) ? defaultValueForType(inputPin->dataType) : inputPin->defaultValue;
            if (inputPin->dataType == EDataType::String)
                return quoteStringLiteral(lit);
            return lit.empty() ? oc::string("0") : lit;
        }
        if (auto it = hoist.find(src); it != hoist.end())
            return it->second; // already computed into a local
        return expandOutput(cg, src, dataStack, hoist);
    }

    // Collects the data outputs an input reads, so their HOIST variables get declared.
    void collectDataOutputs(Codegen& cg, const Pin* inputPin, oc::set<const Pin*>& out, oc::set<const Node*>& path)
    {
        Pin* src = realSourceOfInput(cg.links, inputPin);
        if (!src) return;
        Node* node = src->node;
        if (!findNodeDef(node->getTypeId())) return;
        out.insert(src);
        if (path.count(node)) return; // cycle guard
        path.insert(node);
        for (const auto& pin : node->getInputPins())
            if (pin->dataType != EDataType::Exec)
                collectDataOutputs(cg, pin.get(), out, path);
        path.erase(node);
    }

    // Emits a HOIST variable's declaration once at function scope, after declaring any HOIST deps it reads.
    void declareHoist(Codegen& cg, const Pin* outPin, const HoistMap& hoist, oc::set<const Pin*>& declared)
    {
        if (!declared.insert(outPin).second) return;
        for (const auto& pin : outPin->node->getInputPins())
        {
            if (pin->dataType == EDataType::Exec) continue;
            if (Pin* s = realSourceOfInput(cg.links, pin.get()); s && hoist.count(s))
                declareHoist(cg, s, hoist, declared);
        }
        oc::string decl, ref;
        if (hoistParts(outPin, decl, ref))
        {
            oc::set<const Node*> dataStack;
            const oc::string text = substituteData(cg, decl, outPin->node, dataStack, hoist);
            if (cg.globalDeclared.insert(text).second) // dedup by text: SplitVec3's x/y/z share one decl
                cg.globalDecls += text;
        }
    }

    // Declares a local per return value, calls the generated function, then continues the exec flow.
    oc::string emitFunctionCallStmt(Codegen& cg, Node* node, oc::set<const Node*>& execStack, const HoistMap& hoist)
    {
        const auto& inputs = node->getInputPins();
        const auto& outputs = node->getOutputPins();
        const oc::string cpp = funcCppName(node->getFunctionScriptPath(), node->getFunctionName());
        const oc::string idx = oc::to_string(node->getNodeIdx());

        oc::string out;
        for (size_t o = 1; o < outputs.size(); ++o)
            out += oc::string(memberCppType(outputs[o]->dataType)) + " fret" + idx + "_" + oc::to_string(o - 1) + ";\n";

        out += cpp + "(ctx, self";
        for (size_t k = 1; k < inputs.size(); ++k)
        {
            oc::set<const Node*> dataStack;
            out += ", " + emitDataExpr(cg, inputs[k].get(), dataStack, hoist);
        }
        for (size_t o = 1; o < outputs.size(); ++o)
            out += ", fret" + idx + "_" + oc::to_string(o - 1);
        out += ");\n";

        if (!outputs.empty())
            if (Pin* tgt = realTargetOfOutput(cg.links, outputs[0].get()))
                out += emitExecChain(cg, tgt->node, execStack, tgt);
        return out;
    }

    // Plays the alias the flow entered through. The override mask comes from which overrides are connected.
    oc::string emitTriggerAudioStmt(Codegen& cg, Node* node, oc::set<const Node*>& execStack, const HoistMap& hoist, const Pin* enteredPin)
    {
        const auto& inputs = node->getInputPins();
        auto findInput = [&](oc::string_view name) -> const Pin*
        {
            for (const auto& pin : inputs)
                if (pin->dataType != EDataType::Exec && pin->name == name)
                    return pin.get();
            return nullptr;
        };
        const Pin* componentPin = findInput("Component");
        const Pin* entityPin = findInput("Entity");
        const Pin* positionPin = findInput("Position");
        const Pin* volumePin = findInput("Volume");
        const Pin* pitchPin = findInput("Pitch");

        oc::string alias = enteredPin ? enteredPin->name : oc::string();
        if (alias.empty()) // fallback: first alias pin
            for (const auto& pin : inputs)
                if (pin->dataType == EDataType::Exec && !pin->name.empty()) { alias = pin->name; break; }

        int overrideMask = 0;

        if (positionPin && (!isDefaultToken(positionPin->defaultValue) || realSourceOfInput(cg.links, positionPin))) overrideMask |= 1;
        if (volumePin && (!isDefaultToken(volumePin->defaultValue) || realSourceOfInput(cg.links, volumePin)))       overrideMask |= 2;
        if (pitchPin && (!isDefaultToken(pitchPin->defaultValue) || realSourceOfInput(cg.links, pitchPin)))          overrideMask |= 4;

        oc::set<const Node*> dataStack;
        auto expr = [&](const Pin* pin, const char* fallback)
        {
            return (pin && !isDefaultToken(pin->defaultValue)) ? emitDataExpr(cg, pin, dataStack, hoist) : oc::string(fallback);
        };
        const oc::string componentExpr = componentPin ? emitDataExpr(cg, componentPin, dataStack, hoist) : oc::string("nullptr");
        oc::string out = "ctx->audioTrigger(" + componentExpr + ", " + expr(entityPin, "self") + ", " + quoteStringLiteral(alias) + ", " +
            oc::to_string(overrideMask) + ", " + expr(positionPin, "glm::vec3(0,0,0)") + ", " +
            expr(volumePin, "1.0f") + ", " + expr(pitchPin, "1.0f") + ");\n";

        for (const auto& outPin : node->getOutputPins())
            if (outPin->dataType == EDataType::Exec)
            {
                if (Pin* tgt = realTargetOfOutput(cg.links, outPin.get()))
                    out += emitExecChain(cg, tgt->node, execStack, tgt);
                break;
            }
        return out;
    }

    // Assigns each connected return to the generated out-param ret<k>. Ends the function body.
    oc::string emitFunctionOutputStmt(Codegen& cg, Node* node, const HoistMap& hoist)
    {
        const auto& inputs = node->getInputPins();
        oc::string out;
        for (size_t j = 1; j < inputs.size(); ++j)
        {
            oc::set<const Node*> dataStack;
            out += "ret" + oc::to_string(j - 1) + " = " + emitDataExpr(cg, inputs[j].get(), dataStack, hoist) + ";\n";
        }
        return out;
    }

    oc::string emitExecChain(Codegen& cg, Node* node, oc::set<const Node*>& execStack, const Pin* enteredPin)
    {
        if (!node) return oc::string();
        const NodeDef* def = findNodeDef(node->getTypeId());
        if (!def || execStack.count(node)) return oc::string();

        execStack.insert(node);

        // Maps each HOIST output this statement reads to its variable name. Everything else inlines.
        oc::set<const Pin*> reachable;
        {
            oc::set<const Node*> path;
            for (const auto& pin : node->getInputPins())
                if (pin->dataType != EDataType::Exec)
                    collectDataOutputs(cg, pin.get(), reachable, path);
        }
        HoistMap hoist;
        for (const Pin* pin : reachable)
        {
            oc::string decl, ref;
            if (hoistParts(pin, decl, ref))
            {
                oc::set<const Node*> ds;
                hoist[pin] = substituteData(cg, ref, pin->node, ds, hoist);
            }
        }
        {
            oc::set<const Pin*> declared;
            for (const auto& [pin, name] : hoist)
                declareHoist(cg, pin, hoist, declared);
        }

        oc::string out;
        if (node->isFunctionCall())        out = emitFunctionCallStmt(cg, node, execStack, hoist);
        else if (node->isFunctionOutput()) out = emitFunctionOutputStmt(cg, node, hoist);
        else if (node->isTriggerAudio())   out = emitTriggerAudioStmt(cg, node, execStack, hoist, enteredPin);
        else                               out = substituteExec(cg, def->emit, node, execStack, hoist);
        execStack.erase(node);
        return out;
    }

    // Turns the INDENT_UP / INDENT_DOWN markers into leading pad, one per active level.
    oc::string applyIndent(const oc::string& body, const char* pad)
    {
        oc::string out;
        int depth = 0;
        bool atLineStart = true;
        for (char c : body)
        {
            if (c == INDENT_UP)   { ++depth; continue; }
            if (c == INDENT_DOWN) { if (depth > 0) --depth; continue; }
            if (atLineStart && c != '\n')
            {
                for (int i = 0; i < depth; ++i) out += pad;
                atLineStart = false;
            }
            out += c;
            if (c == '\n') atLineStart = true;
        }
        return out;
    }

    oc::string indentLines(const oc::string& body, const char* pad)
    {
        oc::string out = pad;
        for (char c : body)
        {
            out += c;
            if (c == '\n') out += pad;
        }
        while (!out.empty() && out.back() == ' ') out.pop_back();
        return out;
    }
}

Scene::~Scene()
{
}

void Scene::initialize()
{
    ed::Config config;
    config.SettingsFile = nullptr;
    // Without smooth zoom the library truncates wheel deltas below 1.0 per frame to zero (seen over Remote Desktop).
    config.EnableSmoothZoom = true;
    m_nodeEditorContext = ed::CreateEditor(&config);
    ed::SetCurrentEditor(m_nodeEditorContext);

    if (!loadFromFile(m_scriptPath))
    {
        newGraph();
        saveToFile(m_scriptPath);
    }
}

Node& Scene::createNode()
{
    return *m_nodes.emplace_back(oc::make_unique<Node>((uint32)m_nodes.size()));
}

Node& Scene::addNodeOfType(const oc::string& typeId, ImVec2 pos)
{
    Node& node = createNode();
    if (const NodeDef* def = findNodeDef(typeId))
        node.initFromDef(pos, *def);
    if (m_nodeEditorContext)
        ed::SetNodePosition(node.getId(), pos); // so generateCpp can read positions before the first render
    return node;
}

int Scene::indexOfNode(const Node* node) const
{
    for (int i = 0; i < (int)m_nodes.size(); ++i)
        if (m_nodes[i].get() == node)
            return i;
    return -1;
}

Node* Scene::findEntry(const char* nodeName) const
{
    for (const auto& node : m_nodes)
        if (node->getTypeId() == nodeName)
            return node.get();
    return nullptr;
}

Node* Scene::findScriptData() const
{
    for (const auto& node : m_nodes)
        if (node->isDynamic())
            return node.get();
    return nullptr;
}

Node* Scene::findEventEntry() const
{
    for (const auto& node : m_nodes)
        if (node->isEventNode())
            return node.get();
    return nullptr;
}

void Scene::connectNodes(Node* from, int outIdx, Node* to, int inIdx)
{
    if (!from || !to) return;
    const auto& outputs = from->getOutputPins();
    const auto& inputs = to->getInputPins();
    if (outIdx < 0 || outIdx >= (int)outputs.size() || inIdx < 0 || inIdx >= (int)inputs.size())
        return;

    Pin* outPin = outputs[outIdx].get();
    Pin* inPin = inputs[inIdx].get();
    inPin->numConnections++;
    outPin->numConnections++;
    m_links.emplace_back(oc::make_unique<Link>())->initialize(ed::PinId(inPin), ed::PinId(outPin));
}

void Scene::resolveNodeTypes(Node* node)
{
    if (!node) return;

    oc::set<int> groups;
    for (const auto& pin : node->getInputPins())  if (pin->typeGroup != 0) groups.insert(pin->typeGroup);
    for (const auto& pin : node->getOutputPins()) if (pin->typeGroup != 0) groups.insert(pin->typeGroup);

    for (int group : groups)
    {
        EDataType resolved = EDataType::Wildcard;
        for (const auto& pin : node->getInputPins())
            if (pin->typeGroup == group)
                if (Pin* src = sourceOfInput(m_links, pin.get()); src && src->dataType != EDataType::Wildcard)
                    resolved = src->dataType;
        for (const auto& pin : node->getOutputPins())
            if (pin->typeGroup == group)
                for (const auto& link : m_links)
                    if (link->getOutputId().AsPointer<Pin>() == pin.get())
                        if (Pin* dst = link->getInputId().AsPointer<Pin>(); dst && dst->dataType != EDataType::Wildcard)
                            resolved = dst->dataType;

        auto apply = [&](Pin& pin)
        {
            if (pin.dataType == resolved) return;
            pin.dataType = resolved;
            pin.color = dataTypeColor(resolved);
            pin.shape = resolved == EDataType::Exec ? EPinShape_Flow
                      : pin.mutability != EMutableType::Readable ? EPinShape_Square // keep writable pins square
                      : EPinShape_Circle;
            if (pin.type == EPinType_Input && pin.numConnections == 0 && !isDefaultToken(pin.defaultValue))
                pin.defaultValue = defaultValueForType(resolved);
        };
        for (const auto& pin : node->getInputPins())  if (pin->typeGroup == group) apply(*pin);
        for (const auto& pin : node->getOutputPins()) if (pin->typeGroup == group) apply(*pin);
    }
}

void Scene::removeNode(ed::NodeId nodeId)
{
    Node* node = nodeId.AsPointer<Node>();
    if (!node) return;

    // Deleting a reroute keeps its connection: its source and target are re-linked below.
    Node* rejoinFromNode = nullptr; int rejoinFromIdx = -1;
    Node* rejoinToNode = nullptr;   int rejoinToIdx = -1;
    if (node->isReroute() && !node->getInputPins().empty() && !node->getOutputPins().empty())
    {
        if (Pin* s = sourceOfInput(m_links, node->getInputPins()[0].get()))
        { rejoinFromNode = s->node; rejoinFromIdx = indexOfPin(s->node->getOutputPins(), s); }
        if (Pin* d = targetOfOutput(m_links, node->getOutputPins()[0].get()))
        { rejoinToNode = d->node; rejoinToIdx = indexOfPin(d->node->getInputPins(), d); }
    }
    else if (!node->isReroute())
    {
        // Removes reroute chains touching this node. deleteRerouteChain removes links, so re-scan after each.
        for (;;)
        {
            Link* chainLink = nullptr;
            for (const auto& link : m_links)
            {
                Pin* in = link->getInputId().AsPointer<Pin>();
                Pin* out = link->getOutputId().AsPointer<Pin>();
                Pin* other = (in && in->node == node) ? out : (out && out->node == node) ? in : nullptr;
                if (other && other->node->isReroute()) { chainLink = link.get(); break; }
            }
            if (!chainLink)
                break;
            deleteRerouteChain(chainLink);
        }
    }

    oc::set<Node*> affected;
    oc::erase_if(m_links, [&](const oc::unique_ptr<Link>& link)
    {
        Pin* in = link->getInputId().AsPointer<Pin>();
        Pin* out = link->getOutputId().AsPointer<Pin>();
        if (in && in->node == node) { if (out) { out->numConnections--; affected.insert(out->node); } return true; }
        if (out && out->node == node) { if (in) { in->numConnections--; affected.insert(in->node); } return true; }
        return false;
    });

    oc::erase_if(m_nodes, [&](const oc::unique_ptr<Node>& n) { return n.get() == node; });

    if (rejoinFromNode && rejoinToNode)
        connectNodes(rejoinFromNode, rejoinFromIdx, rejoinToNode, rejoinToIdx);

    for (Node* neighbour : affected)
        resolveNodeTypes(neighbour);
}

// Splits a link with a reroute waypoint at canvasPos (source -> reroute -> target).
void Scene::insertReroute(Link* link, ImVec2 canvasPos)
{
    Pin* out = link->getOutputId().AsPointer<Pin>();
    Pin* in  = link->getInputId().AsPointer<Pin>();
    if (!out || !in)
        return;

    const EDataType type = out->dataType;
    const int outIdx = indexOfPin(out->node->getOutputPins(), out);
    const int inIdx  = indexOfPin(in->node->getInputPins(), in);

    out->numConnections--;
    in->numConnections--;
    oc::erase_if(m_links, [&](const oc::unique_ptr<Link>& l) { return l.get() == link; });

    Node& reroute = addNodeOfType("Reroute", canvasPos);
    reroute.makeReroute(type);

    connectNodes(out->node, outIdx, &reroute, 0);
    connectNodes(&reroute, 0, in->node, inIdx);
}

// Removes a whole routed connection given one of its links: every reroute in the chain, and their links.
void Scene::deleteRerouteChain(Link* link)
{
    oc::set<Node*> reroutes;
    oc::vector<Node*> stack;
    auto addIfReroute = [&](Pin* pin)
    {
        if (pin && pin->node->isReroute() && reroutes.insert(pin->node).second)
            stack.push_back(pin->node);
    };
    addIfReroute(link->getOutputId().AsPointer<Pin>());
    addIfReroute(link->getInputId().AsPointer<Pin>());

    while (!stack.empty())
    {
        Node* r = stack.back(); stack.pop_back();
        if (!r->getInputPins().empty())
            addIfReroute(sourceOfInput(m_links, r->getInputPins()[0].get()));
        if (!r->getOutputPins().empty())
            addIfReroute(targetOfOutput(m_links, r->getOutputPins()[0].get()));
    }
    if (reroutes.empty())
        return;

    oc::set<Node*> affected;
    oc::erase_if(m_links, [&](const oc::unique_ptr<Link>& l)
    {
        Pin* in = l->getInputId().AsPointer<Pin>();
        Pin* out = l->getOutputId().AsPointer<Pin>();
        const bool touches = l.get() == link
            || (in && reroutes.count(in->node)) || (out && reroutes.count(out->node));
        if (!touches)
            return false;
        if (in)  { in->numConnections--;  if (!reroutes.count(in->node))  affected.insert(in->node); }
        if (out) { out->numConnections--; if (!reroutes.count(out->node)) affected.insert(out->node); }
        return true;
    });

    oc::erase_if(m_nodes, [&](const oc::unique_ptr<Node>& n) { return reroutes.count(n.get()) != 0; });

    for (Node* nb : affected)
        resolveNodeTypes(nb);
}

void Scene::removeMemberPin(Node* node, int index)
{
    const auto& outs = node->getOutputPins();
    if (index < 0 || index >= (int)outs.size())
        return;
    Pin* pin = outs[index].get();

    oc::set<Node*> affected;
    oc::erase_if(m_links, [&](const oc::unique_ptr<Link>& link)
    {
        Pin* out = link->getOutputId().AsPointer<Pin>();
        Pin* in = link->getInputId().AsPointer<Pin>();
        if (out == pin) { if (in) { in->numConnections--; affected.insert(in->node); } return true; }
        return false;
    });

    node->eraseOutputPin(index);
    for (Node* n : affected)
        resolveNodeTypes(n);
}

// Replays a member edit on every Script Data node, so they all keep the same member set.
void Scene::applyMemberEdit(const MemberEdit& edit)
{
    oc::vector<Node*> nodes;
    for (const auto& n : m_nodes)
        if (n->isDynamic())
            nodes.push_back(n.get());

    switch (edit.op)
    {
        case EMemberOp::Add:
        {
            const size_t count = nodes.empty() ? 0 : nodes[0]->getOutputPins().size();
            const oc::string name = "member" + oc::to_string(count);
            for (Node* n : nodes)
                n->addMember(edit.type, name);
            break;
        }
        case EMemberOp::Remove:
            for (Node* n : nodes)
                removeMemberPin(n, edit.index); // also drops that member's links
            break;
        case EMemberOp::Rename:
            for (Node* n : nodes)
                if (edit.index >= 0 && edit.index < (int)n->getOutputPins().size())
                    n->getOutputPins()[edit.index]->name = edit.name; // links unaffected (codegen keys off name)
            break;
        case EMemberOp::Retype:
            for (Node* n : nodes)
            {
                if (edit.index >= 0 && edit.index < (int)n->getOutputPins().size())
                {
                    Pin* pin = n->getOutputPins()[edit.index].get();
                    pin->dataType = edit.type;
                    pin->color = dataTypeColor(edit.type);
                }
                pruneIncompatibleLinks(n); // a type change can invalidate a connected link
            }
            break;
        default:
            break;
    }
}

// A freshly added Script Data node starts empty; seed it from an existing one so it matches the shared set.
void Scene::syncNewMemberNode(Node& newNode)
{
    for (const auto& n : m_nodes)
        if (n.get() != &newNode && n->isDynamic())
        {
            for (const auto& pin : n->getOutputPins())
                newNode.addMember(pin->dataType, pin->name);
            return;
        }
}

// Replays an entry edit on every On Event node, so they all keep the same entry set.
void Scene::applyEventEdit(const MemberEdit& edit)
{
    oc::vector<Node*> nodes;
    for (const auto& n : m_nodes)
        if (n->isEventNode())
            nodes.push_back(n.get());

    switch (edit.op)
    {
        case EMemberOp::Add:
        {
            const size_t count = nodes.empty() ? 0 : nodes[0]->getOutputPins().size();
            const oc::string name = "Event" + oc::to_string(count);
            for (Node* n : nodes)
                n->addEventEntry(name);
            break;
        }
        case EMemberOp::Remove:
            for (Node* n : nodes)
                removeMemberPin(n, edit.index); // also drops that entry's links
            break;
        case EMemberOp::Rename:
            for (Node* n : nodes)
                if (edit.index >= 0 && edit.index < (int)n->getOutputPins().size())
                    n->getOutputPins()[edit.index]->name = edit.name;
            break;
        default:
            break;
    }
}

// A freshly added On Event node starts empty; seed it from an existing one so it matches the shared set.
void Scene::syncNewEventNode(Node& newNode)
{
    for (const auto& n : m_nodes)
        if (n.get() != &newNode && n->isEventNode())
        {
            for (const auto& pin : n->getOutputPins())
                newNode.addEventEntry(pin->name);
            return;
        }
}

// Called every frame with the owning entity's aliases. null (no entity selected) leaves the pins as loaded.
void Scene::setAudioAliases(const oc::vector<oc::string>* aliases)
{
    m_audioAliasesKnown = aliases != nullptr;
    if (aliases)
        m_audioAliases = *aliases;
    if (!m_audioAliasesKnown)
        return;
    for (const auto& node : m_nodes)
        if (node->isTriggerAudio())
            syncTriggerAudioPins(*node);
}

// Drops stale alias pins (with their links) and appends missing ones.
void Scene::syncTriggerAudioPins(Node& node)
{
    const auto& inputs = node.getInputPins();
    for (int i = (int)inputs.size() - 1; i >= 0; --i)
    {
        const Pin* pin = inputs[i].get();
        if (pin->dataType != EDataType::Exec)
            continue;
        if (oc::find(m_audioAliases.begin(), m_audioAliases.end(), pin->name) == m_audioAliases.end())
            removeInputPin(&node, i);
    }
    for (const oc::string& alias : m_audioAliases)
    {
        bool present = false;
        for (const auto& pin : node.getInputPins())
            if (pin->dataType == EDataType::Exec && pin->name == alias) { present = true; break; }
        if (!present)
            node.addAudioEntry(alias);
    }
}

// Wires a link dropped on empty canvas to the new node's first compatible pin, if any.
void Scene::autoConnectPending(Node& node)
{
    Pin* danglingPin = m_pendingLinkPin;
    m_pendingLinkPin = nullptr;
    if (!danglingPin)
        return;

    if (danglingPin->type == EPinType_Output)
    {
        const auto& inputs = node.getInputPins();
        for (int i = 0; i < (int)inputs.size(); ++i)
            if (inputs[i]->numConnections == 0 && pinsCompatible(inputs[i].get(), danglingPin))
            {
                connectNodes(danglingPin->node, indexOfPin(danglingPin->node->getOutputPins(), danglingPin), &node, i);
                resolveNodeTypes(danglingPin->node);
                resolveNodeTypes(&node);
                return;
            }
    }
    else
    {
        const auto& outputs = node.getOutputPins();
        for (int i = 0; i < (int)outputs.size(); ++i)
            if (pinsCompatible(danglingPin, outputs[i].get()))
            {
                connectNodes(&node, i, danglingPin->node, indexOfPin(danglingPin->node->getInputPins(), danglingPin));
                resolveNodeTypes(&node);
                resolveNodeTypes(danglingPin->node);
                return;
            }
    }

    pruneOrphanedReroute(danglingPin);
}

// Deletes a reroute chain left with no downstream link, walking upstream through each reroute orphaned in turn.
void Scene::pruneOrphanedReroute(Pin* pin)
{
    while (pin && pin->node->isReroute() && pin->numConnections == 0)
    {
        Node* reroute = pin->node;
        const auto& inputs = reroute->getInputPins();
        Pin* upstream = inputs.empty() ? nullptr : sourceOfInput(m_links, inputs[0].get());
        removeNode(reroute->getId());
        pin = upstream;
    }
}

// Drops an input pin of `node` (and any link feeding it). Mirror of removeMemberPin, which does outputs.
void Scene::removeInputPin(Node* node, int index)
{
    const auto& ins = node->getInputPins();
    if (index < 0 || index >= (int)ins.size())
        return;
    Pin* pin = ins[index].get();

    oc::set<Node*> affected;
    oc::erase_if(m_links, [&](const oc::unique_ptr<Link>& link)
    {
        Pin* in = link->getInputId().AsPointer<Pin>();
        Pin* out = link->getOutputId().AsPointer<Pin>();
        if (in == pin) { if (out) { out->numConnections--; affected.insert(out->node); } return true; }
        return false;
    });

    node->eraseInputPin(index);
    for (Node* n : affected)
        resolveNodeTypes(n);
}

// Applies one param/return edit to a single Function node. Pin 0 is the exec pin, so edited indices are >= 1.
void Scene::applyFunctionEdit(Node* node, const MemberEdit& edit)
{
    const bool inputSide = node->isFunctionOutput();
    const auto& pins = inputSide ? node->getInputPins() : node->getOutputPins();

    switch (edit.op)
    {
        case EMemberOp::Add:
        {
            const int count = (int)pins.size() - 1;
            const oc::string name = (inputSide ? "ret" : "arg") + oc::to_string(count < 0 ? 0 : count);
            if (inputSide) node->addReturn(edit.type, name);
            else           node->addParam(edit.type, name);
            break;
        }
        case EMemberOp::Remove:
            if (inputSide) removeInputPin(node, edit.index);
            else           removeMemberPin(node, edit.index);
            break;
        case EMemberOp::Rename:
            if (edit.index >= 1 && edit.index < (int)pins.size())
                pins[edit.index]->name = edit.name;
            break;
        case EMemberOp::Retype:
            if (edit.index >= 1 && edit.index < (int)pins.size())
            {
                Pin* pin = pins[edit.index].get();
                pin->dataType = edit.type;
                pin->color = dataTypeColor(edit.type);
                pin->defaultValue = defaultValueForType(edit.type);
                // Drop a now-incompatible link on this pin (source->return input, or param output->consumer).
                oc::set<Node*> affected;
                oc::erase_if(m_links, [&](const oc::unique_ptr<Link>& link)
                {
                    Pin* in = link->getInputId().AsPointer<Pin>();
                    Pin* out = link->getOutputId().AsPointer<Pin>();
                    if ((in == pin || out == pin) && in && out && !pinsCompatible(in, out))
                    {
                        in->numConnections--; out->numConnections--;
                        affected.insert(in->node); affected.insert(out->node);
                        return true;
                    }
                    return false;
                });
                for (Node* n : affected)
                    resolveNodeTypes(n);
            }
            break;
        default:
            break;
    }
}

// Reads the (Function Input, Function Output) pair named funcName from a file, via a throwaway Scene.
// Returns false if the file has no such function.
bool Scene::readFunctionSignature(const oc::string& path, const oc::string& funcName,
                                  PinSig& params, PinSig& returns) const
{
    Scene tmp;
    if (!tmp.loadFromFile(path))
        return false;

    Node* inputNode = nullptr;
    for (const auto& node : tmp.m_nodes)
        if (node->isFunctionInput() && node->getFunctionName() == funcName) { inputNode = node.get(); break; }
    if (!inputNode)
        return false;

    const auto& outs = inputNode->getOutputPins();
    for (size_t i = 1; i < outs.size(); ++i)
        params.push_back({ outs[i]->dataType, outs[i]->name });

    if (Node* outputNode = reachableFunctionOutput(tmp.m_links, inputNode))
    {
        const auto& ins = outputNode->getInputPins();
        for (size_t i = 1; i < ins.size(); ++i)
            returns.push_back({ ins[i]->dataType, ins[i]->name });
    }
    return true;
}

// Lists the functions defined in Scripts/*.scr, except the file being edited.
oc::vector<Scene::FunctionRef> Scene::scanImportableFunctions() const
{
    oc::vector<FunctionRef> refs;
    const oc::string dir = "Scripts";
    oc::vector<FileSystem::DirEntry> entries;
    if (!FileSystem::listDirectory(dir, entries, /*allowMainThread*/ true))
        return refs;

    for (const FileSystem::DirEntry& entry : entries)
    {
        if (entry.isDirectory || entry.extension != ".scr")
            continue;
        const oc::string rel = "Scripts/" + entry.name;
        if (rel == m_scriptPath)
            continue;

        Scene tmp;
        if (!tmp.loadFromFile(rel))
            continue;
        const oc::string stem = FileSystem::stem(entry.name);
        for (const auto& node : tmp.m_nodes)
            if (node->isFunctionInput() && !node->getFunctionName().empty())
                refs.push_back({ rel, node->getFunctionName(), stem + ": " + node->getFunctionName() });
    }
    return refs;
}

// Creates a Function Call node mirroring `ref`'s signature. The node remembers (script, function) for codegen.
Node& Scene::importFunction(const FunctionRef& ref, ImVec2 pos)
{
    PinSig params, returns;
    readFunctionSignature(ref.scriptPath, ref.funcName, params, returns);

    Node& node = addNodeOfType("FunctionCall", pos);
    node.setFunctionScriptPath(ref.scriptPath);
    node.setFunctionName(ref.funcName);
    node.makeFunctionCall(params, returns);
    return node;
}

void Scene::pruneIncompatibleLinks(Node* node)
{
    oc::set<Node*> affected;
    oc::erase_if(m_links, [&](const oc::unique_ptr<Link>& link)
    {
        Pin* out = link->getOutputId().AsPointer<Pin>();
        Pin* in = link->getInputId().AsPointer<Pin>();
        if (out && out->node == node && in && !pinsCompatible(in, out))
        {
            in->numConnections--;
            out->numConnections--;
            affected.insert(in->node);
            return true;
        }
        return false;
    });
    for (Node* n : affected)
        resolveNodeTypes(n);
}

void Scene::newGraph()
{
    m_links.clear();
    m_nodes.clear();
    Node& entry = addNodeOfType("EventUpdate", ImVec2(40.0f, 60.0f));
    Node& spawn = addNodeOfType("SpawnPointLight", ImVec2(340.0f, 60.0f));
    connectNodes(&entry, 0, &spawn, 0);
    m_firstFrame = true;
    m_hasBaseline = false;
}

bool Scene::isFunctionScript() const
{
    for (const auto& node : m_nodes)
        if (node->isFunctionInput())
            return true;
    return false;
}

// Emits a static C++ function for every function this script defines and every one reached through Function Call
// nodes, across files. Forward declarations come first, so ordering and recursion do not matter.
void Scene::emitFunctions(oc::string& code)
{
    oc::map<oc::string, oc::unique_ptr<Scene>> loaded;
    auto sceneForPath = [&](const oc::string& path) -> Scene*
    {
        if (path.empty() || path == m_scriptPath) return this;
        if (auto it = loaded.find(path); it != loaded.end()) return it->second.get();
        auto s = oc::make_unique<Scene>();
        Scene* p = s->loadFromFile(path) ? s.get() : nullptr;
        loaded[path] = p ? oc::move(s) : nullptr;
        return p;
    };

    struct Discovered { Scene* scene = nullptr; oc::string funcName; PinSig params, returns; Node* inputNode = nullptr; };
    oc::map<oc::string, Discovered> byCpp; // cppName -> resolved info (inputNode null = couldn't resolve)
    oc::vector<oc::pair<oc::string, oc::string>> worklist; // (scriptPath, funcName) still to resolve

    if (isFunctionScript())
        for (const auto& node : m_nodes)
            if (node->isFunctionInput())
                worklist.push_back({ m_scriptPath, node->getFunctionName() });
    for (const auto& node : m_nodes)
        if (node->isFunctionCall())
            worklist.push_back({ node->getFunctionScriptPath(), node->getFunctionName() });

    while (!worklist.empty())
    {
        const auto [path, name] = worklist.back();
        worklist.pop_back();
        const oc::string cpp = funcCppName(path, name);
        if (byCpp.count(cpp)) continue;

        Discovered d;
        Scene* s = sceneForPath(path);
        if (s)
        {
            d.scene = s;
            d.funcName = name;
            for (const auto& n : s->m_nodes)
                if (n->isFunctionInput() && n->getFunctionName() == name) { d.inputNode = n.get(); break; }
            Node* outputNode = d.inputNode ? reachableFunctionOutput(s->m_links, d.inputNode) : nullptr;
            if (d.inputNode)
                for (size_t i = 1; i < d.inputNode->getOutputPins().size(); ++i)
                    d.params.push_back({ d.inputNode->getOutputPins()[i]->dataType, d.inputNode->getOutputPins()[i]->name });
            if (outputNode)
                for (size_t i = 1; i < outputNode->getInputPins().size(); ++i)
                    d.returns.push_back({ outputNode->getInputPins()[i]->dataType, outputNode->getInputPins()[i]->name });
            for (const auto& n : s->m_nodes)
                if (n->isFunctionCall())
                    worklist.push_back({ n->getFunctionScriptPath(), n->getFunctionName() });
        }
        byCpp[cpp] = oc::move(d);
    }

    // Parameters and returns are named by position (param<k> / ret<k>), as the body and the calls expect.
    auto signature = [](const Discovered& d, const oc::string& cpp)
    {
        oc::string s = "void " + cpp + "(const ScriptContext* ctx, Entity* self";
        for (size_t i = 0; i < d.params.size(); ++i)  s += oc::string(", ") + memberCppType(d.params[i].first) + " param" + oc::to_string(i);
        for (size_t i = 0; i < d.returns.size(); ++i) s += oc::string(", ") + memberCppType(d.returns[i].first) + "& ret" + oc::to_string(i);
        s += ")";
        return s;
    };

    bool any = false;
    for (const auto& [cpp, d] : byCpp)
        if (d.inputNode) { code += "static " + signature(d, cpp) + ";\n"; any = true; }
    if (any) code += "\n";

    for (const auto& [cpp, d] : byCpp)
    {
        if (!d.inputNode) continue;
        code += "static " + signature(d, cpp) + "\n{\n";

        Codegen cg{ d.scene->m_links };
        oc::set<const Node*> execStack;
        oc::string chain;
        Pin* execOut = d.inputNode->getOutputPins().empty() ? nullptr : d.inputNode->getOutputPins()[0].get();
        if (execOut)
            if (Pin* tgt = realTargetOfOutput(cg.links, execOut))
                chain = emitExecChain(cg, tgt->node, execStack, tgt);

        const oc::string body = applyIndent(cg.globalDecls + chain, "    ");
        if (!body.empty())
            code += indentLines(body, "    ");
        code += "}\n\n";
    }
}

oc::string Scene::generateCpp()
{
    if (m_nodeEditorContext)
        ed::SetCurrentEditor(m_nodeEditorContext);

    oc::string code;
    // The .scr is body-only: no ScriptAPI.h and no build mode. The compiler wrapper supplies them, so one file serves both builds.
    const bool functionScript = isFunctionScript();

    // Script Data becomes a persistent struct; the host allocates it using ScriptDataSize().
    Node* dataNode = findScriptData();
    if (dataNode)
    {
        code += "struct ScriptData\n{\n";
        for (const auto& pin : dataNode->getOutputPins())
            if (!pin->name.empty())
                code += oc::string("    ") + memberCppType(pin->dataType) + " " + pin->name + ";\n";
        code += "};\n";
        code += "SCRIPT_EXPORT unsigned int ScriptDataSize() { return (unsigned int)sizeof(ScriptData); }\n";
    }

    // Helper functions (uniquely named <stem>_<func>) before the entry points that call them.
    code += "\n";
    emitFunctions(code);

    if (Node* entry = !functionScript ? findEntry("OnSpawn") : nullptr)
    {
        code += "SCRIPT_EXPORT void OnSpawn(const ScriptContext* ctx, Entity* self, void* scriptData)\n{\n";

        Codegen cg{ m_links };
        oc::set<const Node*> execStack;
        const oc::string chain = emitExecChain(cg, entry, execStack);
        oc::string bodyRaw;
        if (dataNode)
            bodyRaw += "ScriptData* data = (ScriptData*)scriptData;\n";
        bodyRaw += cg.globalDecls + chain;
        const oc::string body = applyIndent(bodyRaw, "    ");
        if (!body.empty())
            code += indentLines(body, "    ");

        code += "}\n\n";
    }

    if (Node* entry = !functionScript ? findEntry("OnDestroy") : nullptr)
    {
        code += "SCRIPT_EXPORT void OnDestroy(const ScriptContext* ctx, Entity* self, void* scriptData)\n{\n";

        Codegen cg{ m_links };
        oc::set<const Node*> execStack;
        const oc::string chain = emitExecChain(cg, entry, execStack);
        oc::string bodyRaw;
        if (dataNode)
            bodyRaw += "ScriptData* data = (ScriptData*)scriptData;\n";
        bodyRaw += cg.globalDecls + chain;
        const oc::string body = applyIndent(bodyRaw, "    ");
        if (!body.empty())
            code += indentLines(body, "    ");

        code += "}\n\n";
    }

    // Parameter names must match the OnPhysicsEvent NodeDef's output pins.
    if (Node* entry = !functionScript ? findEntry("OnPhysicsEvent") : nullptr)
    {
        code += "SCRIPT_EXPORT void OnPhysicsEvent(const ScriptContext* ctx, Entity* self, Entity* physOther, "
                "int physBegin, int physSensor, long long physContactId, void* scriptData)\n{\n";

        Codegen cg{ m_links };
        oc::set<const Node*> execStack;
        const oc::string chain = emitExecChain(cg, entry, execStack);
        oc::string bodyRaw;
        if (dataNode)
            bodyRaw += "ScriptData* data = (ScriptData*)scriptData;\n";
        bodyRaw += cg.globalDecls + chain;
        const oc::string body = applyIndent(bodyRaw, "    ");
        if (!body.empty())
            code += indentLines(body, "    ");

        code += "}\n\n";
    }

    // Dispatches by entry index. The index is the entry's position, matching ScriptEventName.
    if (Node* eventNode = !functionScript ? findEventEntry() : nullptr)
    {
        const auto& entries = eventNode->getOutputPins();

        code += "SCRIPT_EXPORT int ScriptEventCount() { return " + oc::to_string(entries.size()) + "; }\n";
        code += "SCRIPT_EXPORT const char* ScriptEventName(int eventIdx)\n{\n    switch (eventIdx)\n    {\n";
        for (int i = 0; i < (int)entries.size(); ++i)
            code += "    case " + oc::to_string(i) + ": return \"" + entries[i]->name + "\";\n";
        code += "    default: return \"\";\n    }\n}\n";

        code += "SCRIPT_EXPORT void OnEvent(const ScriptContext* ctx, Entity* self, int eventIdx, void* scriptData)\n{\n";

        Codegen cg{ m_links };
        oc::string dispatch;
        dispatch += "switch (eventIdx) {\n";
        for (int i = 0; i < (int)entries.size(); ++i)
        {
            Pin* tgt = realTargetOfOutput(m_links, entries[i].get());
            if (!tgt) continue;
            oc::set<const Node*> execStack;
            const oc::string chain = emitExecChain(cg, tgt->node, execStack, tgt);
            dispatch += "case " + oc::to_string(i) + ":\n{\n" +
                oc::string(1, INDENT_UP) + chain + oc::string(1, INDENT_DOWN) + "} break;\n";
        }
        dispatch += "}\n";

        oc::string bodyRaw;
        if (dataNode)
            bodyRaw += "ScriptData* data = (ScriptData*)scriptData;\n";
        bodyRaw += cg.globalDecls + dispatch;
        const oc::string body = applyIndent(bodyRaw, "    ");
        if (!body.empty())
            code += indentLines(body, "    ");

        code += "}\n\n";
    }

    if (Node* entry = !functionScript ? findEntry("Update") : nullptr)
    {
        code += "SCRIPT_EXPORT void Update(const ScriptContext* ctx, Entity* self, float dt, void* scriptData)\n{\n";

        Codegen cg{ m_links };
        oc::set<const Node*> execStack;
        const oc::string chain = emitExecChain(cg, entry, execStack);
        oc::string bodyRaw;
        if (dataNode)
            bodyRaw += "ScriptData* data = (ScriptData*)scriptData;\n";
        bodyRaw += cg.globalDecls + chain;
        const oc::string body = applyIndent(bodyRaw, "    ");
        if (!body.empty())
            code += indentLines(body, "    ");

        code += "}\n\n";
    }

    // Registers the entry points. Empty in the DLL build; placed after the definitions so the macros can take their addresses.
    code += "\n";
    if (dataNode)                                       code += "REGISTER_SCRIPT_DATA_SIZE()\n";
    if (!functionScript && findEntry("OnSpawn"))        code += "REGISTER_ON_SPAWN()\n";
    if (!functionScript && findEntry("OnDestroy"))      code += "REGISTER_ON_DESTROY()\n";
    if (!functionScript && findEntry("OnPhysicsEvent")) code += "REGISTER_ON_PHYSICS_EVENT()\n";
    if (!functionScript && findEventEntry())            code += "REGISTER_ON_EVENT()\n";
    if (!functionScript && findEntry("Update"))         code += "REGISTER_UPDATE()\n";
    code += "\n";

    code += serializeGraph();
    return code;
}

oc::string Scene::serializeGraph()
{
    oc::string s = "//@graph 1\n";

    for (int i = 0; i < (int)m_nodes.size(); ++i)
    {
        const Node* node = m_nodes[i].get();
        const ImVec2 pos = m_nodeEditorContext ? ed::GetNodePosition(node->getId()) : ImVec2(0.0f, 0.0f);
        s += "//@node " + oc::to_string(i) + " " + node->getTypeId() + " " +
             oc::to_string((int)pos.x) + " " + oc::to_string((int)pos.y) + "\n";
    }

    // Label boxes: their size and caption (caption is rest-of-line, so it may contain spaces).
    for (int i = 0; i < (int)m_nodes.size(); ++i)
        if (m_nodes[i]->isLabel())
        {
            const ImVec2 size = m_nodes[i]->getLabelSize();
            s += "//@labelsize " + oc::to_string(i) + " " + oc::to_string((int)size.x) + " " + oc::to_string((int)size.y) + "\n";
            s += "//@labeltext " + oc::to_string(i) + " " + m_nodes[i]->getLabelText() + "\n";
        }

    for (int i = 0; i < (int)m_nodes.size(); ++i)
        if (m_nodes[i]->isReroute() && !m_nodes[i]->getInputPins().empty())
            s += "//@reroute " + oc::to_string(i) + " " + dataTypeToken(m_nodes[i]->getInputPins()[0]->dataType) + "\n";

    // Emitted before links, which reference these pins by index.
    for (int i = 0; i < (int)m_nodes.size(); ++i)
        if (m_nodes[i]->isDynamic())
            for (const auto& pin : m_nodes[i]->getOutputPins())
                s += "//@member " + oc::to_string(i) + " " + memberTypeToken(pin->dataType) + " " + pin->name + "\n";

    for (int i = 0; i < (int)m_nodes.size(); ++i)
        if (m_nodes[i]->isEventNode())
            for (const auto& pin : m_nodes[i]->getOutputPins())
                s += "//@event " + oc::to_string(i) + " " + pin->name + "\n";

    for (int i = 0; i < (int)m_nodes.size(); ++i)
        if (m_nodes[i]->isTriggerAudio())
            for (const auto& pin : m_nodes[i]->getInputPins())
                if (pin->dataType == EDataType::Exec)
                    s += "//@audioentry " + oc::to_string(i) + " " + pin->name + "\n";

    // Function params and returns are the pins after the exec pin. Emitted before links, as for members.
    for (int i = 0; i < (int)m_nodes.size(); ++i)
    {
        const Node* node = m_nodes[i].get();
        if (node->isFunctionInput())
        {
            s += "//@funcname " + oc::to_string(i) + " " + node->getFunctionName() + "\n";
            const auto& outs = node->getOutputPins();
            for (size_t j = 1; j < outs.size(); ++j)
                s += "//@param " + oc::to_string(i) + " " + memberTypeToken(outs[j]->dataType) + " " + outs[j]->name + "\n";
        }
        else if (node->isFunctionOutput())
        {
            // No //@funcname: a Function Output has no name - codegen pairs it to its Input by exec reachability.
            const auto& ins = node->getInputPins();
            for (size_t j = 1; j < ins.size(); ++j)
                s += "//@return " + oc::to_string(i) + " " + memberTypeToken(ins[j]->dataType) + " " + ins[j]->name + "\n";
        }
        else if (node->isFunctionCall())
        {
            s += "//@funccall " + oc::to_string(i) + " " + node->getFunctionScriptPath() + " " + node->getFunctionName() + "\n";
            const auto& ins = node->getInputPins();
            for (size_t j = 1; j < ins.size(); ++j)
                s += "//@callparam " + oc::to_string(i) + " " + memberTypeToken(ins[j]->dataType) + " " + ins[j]->name + "\n";
            const auto& outs = node->getOutputPins();
            for (size_t j = 1; j < outs.size(); ++j)
                s += "//@callret " + oc::to_string(i) + " " + memberTypeToken(outs[j]->dataType) + " " + outs[j]->name + "\n";
        }
    }

    for (int i = 0; i < (int)m_nodes.size(); ++i)
    {
        const auto& inputs = m_nodes[i]->getInputPins();
        for (int j = 0; j < (int)inputs.size(); ++j)
            if (inputs[j]->dataType != EDataType::Exec)
                s += "//@pin " + oc::to_string(i) + " " + oc::to_string(j) + " " + inputs[j]->defaultValue + "\n";
    }

    for (int i = 0; i < (int)m_nodes.size(); ++i)
        if (m_nodes[i]->getEnumSelection() != 0)
            s += "//@enum " + oc::to_string(i) + " " + oc::to_string(m_nodes[i]->getEnumSelection()) + "\n";

    for (const auto& link : m_links)
    {
        Pin* out = link->getOutputId().AsPointer<Pin>();
        Pin* in = link->getInputId().AsPointer<Pin>();
        if (!out || !in) continue;
        const int fromIdx = indexOfNode(out->node);
        const int toIdx = indexOfNode(in->node);
        const int fo = indexOfPin(out->node->getOutputPins(), out);
        const int ti = indexOfPin(in->node->getInputPins(), in);
        if (fromIdx < 0 || toIdx < 0 || fo < 0 || ti < 0) continue;
        s += "//@link " + oc::to_string(fromIdx) + " " + oc::to_string(fo) + " " +
             oc::to_string(toIdx) + " " + oc::to_string(ti) + "\n";
    }

    return s;
}

bool Scene::saveToFile(const oc::string& path)
{
    const oc::string code = generateCpp();
    // Editor save: an explicit user action on the main thread.
    if (!FileSystem::writeFileStr(path, code, /*allowMainThread*/ true))
        return false;
    m_hasBaseline = false;
    return true;
}

namespace
{
    struct LineReader
    {
        const oc::string& s;
        size_t pos = 0;
        void skipWs() { while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t')) ++pos; }
        oc::string token() { skipWs(); size_t start = pos; while (pos < s.size() && s[pos] != ' ' && s[pos] != '\t') ++pos; return s.substr(start, pos - start); }
        oc::string rest() { skipWs(); oc::string r = s.substr(pos); while (!r.empty() && (r.back() == '\r' || r.back() == '\n')) r.pop_back(); return r; }
    };

    int toInt(const oc::string& s)
    {
        int sign = 1; size_t i = 0;
        if (i < s.size() && (s[i] == '-' || s[i] == '+')) { sign = s[i] == '-' ? -1 : 1; ++i; }
        int v = 0;
        for (; i < s.size() && s[i] >= '0' && s[i] <= '9'; ++i) v = v * 10 + (s[i] - '0');
        return v * sign;
    }
}

// Parses //@-tags into the graph, shared by loadFromFile and pasteFromClipboard. Does not clear the graph.
// byIndex receives the new nodes, indexed by the snippet's own //@node indices.
void Scene::loadLinesIntoGraph(const oc::vector<oc::string>& lines, ImVec2 offset, oc::vector<Node*>& byIndex)
{
    // pass 1: nodes
    for (const oc::string& ln : lines)
    {
        LineReader r{ ln };
        if (r.token() != "//@node") continue;
        const int idx = toInt(r.token());
        const oc::string typeId = r.token();
        const int x = toInt(r.token());
        const int y = toInt(r.token());
        if (!findNodeDef(typeId)) continue;
        Node& n = addNodeOfType(typeId, ImVec2((float)x + offset.x, (float)y + offset.y));
        if ((int)byIndex.size() <= idx) byIndex.resize(idx + 1, nullptr);
        byIndex[idx] = &n;
    }

    // pass 1a: Reroute pins (before links, which reference these pins by index)
    for (const oc::string& ln : lines)
    {
        LineReader r{ ln };
        if (r.token() != "//@reroute") continue;
        const int ni = toInt(r.token());
        const oc::string typeTok = r.token();
        if (ni >= 0 && ni < (int)byIndex.size() && byIndex[ni] && byIndex[ni]->isReroute())
            byIndex[ni]->makeReroute(dataTypeFromToken(typeTok));
    }

    // pass 1b: Script Data members (before links, which reference these output pins by index)
    for (const oc::string& ln : lines)
    {
        LineReader r{ ln };
        if (r.token() != "//@member") continue;
        const int ni = toInt(r.token());
        const oc::string typeTok = r.token();
        const oc::string name = r.token();
        if (ni < 0 || ni >= (int)byIndex.size() || !byIndex[ni] || !byIndex[ni]->isDynamic()) continue;
        byIndex[ni]->addMember(memberTypeFromToken(typeTok), name);
    }

    // pass 1b2: On Event entries (before links, which reference these output pins by index)
    for (const oc::string& ln : lines)
    {
        LineReader r{ ln };
        if (r.token() != "//@event") continue;
        const int ni = toInt(r.token());
        const oc::string name = r.rest();
        if (ni < 0 || ni >= (int)byIndex.size() || !byIndex[ni] || !byIndex[ni]->isEventNode()) continue;
        byIndex[ni]->addEventEntry(name);
    }

    // pass 1b2b: Trigger Audio alias entries (before links, which reference these input pins by index)
    for (const oc::string& ln : lines)
    {
        LineReader r{ ln };
        if (r.token() != "//@audioentry") continue;
        const int ni = toInt(r.token());
        const oc::string name = r.rest();
        if (ni < 0 || ni >= (int)byIndex.size() || !byIndex[ni] || !byIndex[ni]->isTriggerAudio()) continue;
        byIndex[ni]->addAudioEntry(name);
    }

    // pass 1b3: Function boundary + call nodes (before links, which reference these pins by index)
    for (const oc::string& ln : lines) // function names first (pairs Input/Output, titles Call)
    {
        LineReader r{ ln };
        if (r.token() != "//@funcname") continue;
        const int ni = toInt(r.token());
        const oc::string name = r.token();
        if (ni >= 0 && ni < (int)byIndex.size() && byIndex[ni])
            byIndex[ni]->setFunctionName(name);
    }
    for (const oc::string& ln : lines) // Function Input parameters (its output pins)
    {
        LineReader r{ ln };
        if (r.token() != "//@param") continue;
        const int ni = toInt(r.token());
        const oc::string typeTok = r.token();
        const oc::string name = r.token();
        if (ni >= 0 && ni < (int)byIndex.size() && byIndex[ni] && byIndex[ni]->isFunctionInput())
            byIndex[ni]->addParam(memberTypeFromToken(typeTok), name);
    }
    for (const oc::string& ln : lines) // Function Output returns (its input pins)
    {
        LineReader r{ ln };
        if (r.token() != "//@return") continue;
        const int ni = toInt(r.token());
        const oc::string typeTok = r.token();
        const oc::string name = r.token();
        if (ni >= 0 && ni < (int)byIndex.size() && byIndex[ni] && byIndex[ni]->isFunctionOutput())
            byIndex[ni]->addReturn(memberTypeFromToken(typeTok), name);
    }
    {
        // Function Call signatures are stored inline, so a load does not re-read the referenced file.
        oc::map<int, PinSig> callParams, callReturns;
        oc::map<int, oc::pair<oc::string, oc::string>> callTargets;
        for (const oc::string& ln : lines)
        {
            LineReader r{ ln };
            const oc::string tag = r.token();
            if (tag == "//@funccall")
            {
                const int ni = toInt(r.token());
                const oc::string path2 = r.token();
                const oc::string name = r.token();
                callTargets[ni] = { path2, name };
            }
            else if (tag == "//@callparam")
            {
                const int ni = toInt(r.token());
                const oc::string typeTok = r.token();
                const oc::string name = r.token();
                callParams[ni].push_back({ memberTypeFromToken(typeTok), name });
            }
            else if (tag == "//@callret")
            {
                const int ni = toInt(r.token());
                const oc::string typeTok = r.token();
                const oc::string name = r.token();
                callReturns[ni].push_back({ memberTypeFromToken(typeTok), name });
            }
        }
        for (const auto& [ni, target] : callTargets)
        {
            if (ni < 0 || ni >= (int)byIndex.size() || !byIndex[ni] || !byIndex[ni]->isFunctionCall())
                continue;
            byIndex[ni]->setFunctionScriptPath(target.first);
            byIndex[ni]->setFunctionName(target.second);
            byIndex[ni]->makeFunctionCall(callParams[ni], callReturns[ni]);
        }
    }

    // pass 1c: Label box size + caption
    for (const oc::string& ln : lines)
    {
        LineReader r{ ln };
        const oc::string tag = r.token();
        if (tag == "//@labelsize")
        {
            const int ni = toInt(r.token());
            const int w = toInt(r.token());
            const int h = toInt(r.token());
            if (ni >= 0 && ni < (int)byIndex.size() && byIndex[ni] && byIndex[ni]->isLabel())
                byIndex[ni]->setLabelSize(ImVec2((float)w, (float)h));
        }
        else if (tag == "//@labeltext")
        {
            const int ni = toInt(r.token());
            const oc::string text = r.rest();
            if (ni >= 0 && ni < (int)byIndex.size() && byIndex[ni] && byIndex[ni]->isLabel())
                byIndex[ni]->setLabelText(text);
        }
    }

    // pass 2: links (before defaults, so wildcard groups can resolve from them first)
    for (const oc::string& ln : lines)
    {
        LineReader r{ ln };
        if (r.token() != "//@link") continue;
        const int a = toInt(r.token());
        const int b = toInt(r.token());
        const int c = toInt(r.token());
        const int d = toInt(r.token());
        Node* from = (a >= 0 && a < (int)byIndex.size()) ? byIndex[a] : nullptr;
        Node* to = (c >= 0 && c < (int)byIndex.size()) ? byIndex[c] : nullptr;
        connectNodes(from, b, to, d);
    }

    // pass 3: resolve wildcard types from the now-restored links (may reset unconnected defaults)
    for (Node* node : byIndex)
        resolveNodeTypes(node);

    // pass 4: input pin defaults (after resolution, so saved literals win over type defaults)
    for (const oc::string& ln : lines)
    {
        LineReader r{ ln };
        if (r.token() != "//@pin") continue;
        const int ni = toInt(r.token());
        const int pi = toInt(r.token());
        const oc::string lit = r.rest();
        if (ni < 0 || ni >= (int)byIndex.size() || !byIndex[ni]) continue;
        const auto& inputs = byIndex[ni]->getInputPins();
        if (pi >= 0 && pi < (int)inputs.size())
            inputs[pi]->defaultValue = lit;
    }

    // pass 5: dropdown-property selections
    for (const oc::string& ln : lines)
    {
        LineReader r{ ln };
        if (r.token() != "//@enum") continue;
        const int ni = toInt(r.token());
        const int sel = toInt(r.token());
        if (ni >= 0 && ni < (int)byIndex.size() && byIndex[ni])
            byIndex[ni]->setEnumSelection(sel);
    }
}

// Deletes reroutes left orphaned by a paste or duplicate, since only fully selected links are copied. Nulls them in byIndex.
void Scene::pruneDanglingReroutes(oc::vector<Node*>& byIndex)
{
    for (Node*& n : byIndex)
    {
        if (!n || !n->isReroute())
            continue;
        const auto& inputs = n->getInputPins();
        const auto& outputs = n->getOutputPins();
        const bool bothConnected = !inputs.empty() && !outputs.empty() &&
            inputs[0]->numConnections > 0 && outputs[0]->numConnections > 0;
        if (!bothConnected)
        {
            removeNode(n->getId());
            n = nullptr;
        }
    }
}

bool Scene::loadFromFile(const oc::string& path)
{
    if (!FileSystem::exists(path, /*allowMainThread*/ true))
        return false;
    std::istringstream file(oc::toStd(FileSystem::readFileStr(path, /*allowMainThread*/ true)));

    oc::vector<oc::string> lines;
    oc::string line;
    while (oc::getline(file, line))
        lines.push_back(line);

    m_links.clear();
    m_nodes.clear();
    oc::vector<Node*> byIndex;
    loadLinesIntoGraph(lines, ImVec2(0.0f, 0.0f), byIndex);

    m_firstFrame = true;
    m_hasBaseline = false;
    return !m_nodes.empty();
}

// Like serializeGraph, but for a subset: nodes get local indices 0..N-1, and only the given links are written.
oc::string Scene::serializeSubset(const oc::vector<Node*>& nodes, const oc::vector<Link*>& links)
{
    oc::map<const Node*, int> localIndex;
    for (int i = 0; i < (int)nodes.size(); ++i)
        localIndex[nodes[i]] = i;

    oc::string s = "//@nodeclip 1\n";

    for (int i = 0; i < (int)nodes.size(); ++i)
    {
        const Node* node = nodes[i];
        const ImVec2 pos = m_nodeEditorContext ? ed::GetNodePosition(node->getId()) : ImVec2(0.0f, 0.0f);
        s += "//@node " + oc::to_string(i) + " " + node->getTypeId() + " " +
             oc::to_string((int)pos.x) + " " + oc::to_string((int)pos.y) + "\n";
    }

    for (int i = 0; i < (int)nodes.size(); ++i)
        if (nodes[i]->isLabel())
        {
            const ImVec2 size = nodes[i]->getLabelSize();
            s += "//@labelsize " + oc::to_string(i) + " " + oc::to_string((int)size.x) + " " + oc::to_string((int)size.y) + "\n";
            s += "//@labeltext " + oc::to_string(i) + " " + nodes[i]->getLabelText() + "\n";
        }

    for (int i = 0; i < (int)nodes.size(); ++i)
        if (nodes[i]->isReroute() && !nodes[i]->getInputPins().empty())
            s += "//@reroute " + oc::to_string(i) + " " + dataTypeToken(nodes[i]->getInputPins()[0]->dataType) + "\n";

    for (int i = 0; i < (int)nodes.size(); ++i)
        if (nodes[i]->isDynamic())
            for (const auto& pin : nodes[i]->getOutputPins())
                s += "//@member " + oc::to_string(i) + " " + memberTypeToken(pin->dataType) + " " + pin->name + "\n";

    for (int i = 0; i < (int)nodes.size(); ++i)
        if (nodes[i]->isEventNode())
            for (const auto& pin : nodes[i]->getOutputPins())
                s += "//@event " + oc::to_string(i) + " " + pin->name + "\n";

    for (int i = 0; i < (int)nodes.size(); ++i)
        if (nodes[i]->isTriggerAudio())
            for (const auto& pin : nodes[i]->getInputPins())
                if (pin->dataType == EDataType::Exec)
                    s += "//@audioentry " + oc::to_string(i) + " " + pin->name + "\n";

    for (int i = 0; i < (int)nodes.size(); ++i)
    {
        const Node* node = nodes[i];
        if (node->isFunctionInput())
        {
            s += "//@funcname " + oc::to_string(i) + " " + node->getFunctionName() + "\n";
            const auto& outs = node->getOutputPins();
            for (size_t j = 1; j < outs.size(); ++j)
                s += "//@param " + oc::to_string(i) + " " + memberTypeToken(outs[j]->dataType) + " " + outs[j]->name + "\n";
        }
        else if (node->isFunctionOutput())
        {
            const auto& ins = node->getInputPins();
            for (size_t j = 1; j < ins.size(); ++j)
                s += "//@return " + oc::to_string(i) + " " + memberTypeToken(ins[j]->dataType) + " " + ins[j]->name + "\n";
        }
        else if (node->isFunctionCall())
        {
            s += "//@funccall " + oc::to_string(i) + " " + node->getFunctionScriptPath() + " " + node->getFunctionName() + "\n";
            const auto& ins = node->getInputPins();
            for (size_t j = 1; j < ins.size(); ++j)
                s += "//@callparam " + oc::to_string(i) + " " + memberTypeToken(ins[j]->dataType) + " " + ins[j]->name + "\n";
            const auto& outs = node->getOutputPins();
            for (size_t j = 1; j < outs.size(); ++j)
                s += "//@callret " + oc::to_string(i) + " " + memberTypeToken(outs[j]->dataType) + " " + outs[j]->name + "\n";
        }
    }

    for (int i = 0; i < (int)nodes.size(); ++i)
    {
        const auto& inputs = nodes[i]->getInputPins();
        for (int j = 0; j < (int)inputs.size(); ++j)
            if (inputs[j]->dataType != EDataType::Exec)
                s += "//@pin " + oc::to_string(i) + " " + oc::to_string(j) + " " + inputs[j]->defaultValue + "\n";
    }

    for (int i = 0; i < (int)nodes.size(); ++i)
        if (nodes[i]->getEnumSelection() != 0)
            s += "//@enum " + oc::to_string(i) + " " + oc::to_string(nodes[i]->getEnumSelection()) + "\n";

    for (const Link* link : links)
    {
        Pin* out = link->getOutputId().AsPointer<Pin>();
        Pin* in = link->getInputId().AsPointer<Pin>();
        if (!out || !in) continue;
        const auto fromIt = localIndex.find(out->node);
        const auto toIt = localIndex.find(in->node);
        if (fromIt == localIndex.end() || toIt == localIndex.end()) continue;
        const int fo = indexOfPin(out->node->getOutputPins(), out);
        const int ti = indexOfPin(in->node->getInputPins(), in);
        if (fo < 0 || ti < 0) continue;
        s += "//@link " + oc::to_string(fromIt->second) + " " + oc::to_string(fo) + " " +
             oc::to_string(toIt->second) + " " + oc::to_string(ti) + "\n";
    }

    return s;
}

// The selected nodes (with the reroutes between them) and every link whose both ends are in that set.
void Scene::collectSelection(oc::vector<Node*>& nodes, oc::vector<Link*>& links) const
{
    const int selCount = ed::GetSelectedObjectCount();
    if (selCount <= 0)
        return;
    oc::vector<ed::NodeId> nodeIds(selCount);
    const int nodeCount = ed::GetSelectedNodes(nodeIds.data(), selCount);

    oc::set<Node*> selected;
    for (int i = 0; i < nodeCount; ++i)
        if (Node* n = nodeIds[i].AsPointer<Node>())
            if (selected.insert(n).second)
                nodes.push_back(n);
    if (nodes.empty())
        return;

    addReroutesBetweenSelected(selected, nodes, m_links);

    for (const auto& link : m_links)
    {
        Pin* out = link->getOutputId().AsPointer<Pin>();
        Pin* in = link->getInputId().AsPointer<Pin>();
        if (out && in && selected.count(out->node) && selected.count(in->node))
            links.push_back(link.get());
    }
}

// Copies the selection to the OS clipboard, so paste also works across open scripts.
void Scene::copySelectedToClipboard()
{
    oc::vector<Node*> nodes;
    oc::vector<Link*> links;
    collectSelection(nodes, links);
    if (nodes.empty())
        return;

    ImGui::SetClipboardText(serializeSubset(nodes, links).c_str());
}

// Ctrl+V: rebuilds a clipping from the OS clipboard, centred on canvasPos. Ignores text that is not a clipping.
void Scene::pasteFromClipboard(ImVec2 canvasPos)
{
    const char* clip = ImGui::GetClipboardText();
    if (!clip)
        return;
    const oc::string text(clip);
    if (text.rfind("//@nodeclip", 0) != 0)
        return;

    oc::vector<oc::string> lines = splitLines(text);

    // Centres the pasted selection's average node position on the cursor, keeping the relative layout.
    float sumX = 0.0f, sumY = 0.0f;
    int nodeCount = 0;
    for (const oc::string& ln : lines)
    {
        LineReader r{ ln };
        if (r.token() != "//@node") continue;
        r.token(); r.token(); // skip index, typeId
        sumX += (float)toInt(r.token());
        sumY += (float)toInt(r.token());
        ++nodeCount;
    }
    if (nodeCount == 0)
        return;

    const ImVec2 offset = ImVec2(canvasPos.x - sumX / nodeCount, canvasPos.y - sumY / nodeCount);

    oc::vector<Node*> byIndex;
    loadLinesIntoGraph(lines, offset, byIndex);
    pruneDanglingReroutes(byIndex);

    ed::ClearSelection();
    for (Node* n : byIndex)
        if (n)
            ed::SelectNode(n->getId(), true);
}

// Node context menu Duplicate: clones the clicked node and the selection, offset from the originals.
void Scene::duplicateSelection(ed::NodeId clickedId)
{
    ed::SelectNode(clickedId, true);

    oc::vector<Node*> nodes;
    oc::vector<Link*> links;
    collectSelection(nodes, links);
    if (nodes.empty())
        return;

    const oc::vector<oc::string> lines = splitLines(serializeSubset(nodes, links));
    constexpr ImVec2 kDuplicateOffset(30.0f, 30.0f);

    oc::vector<Node*> byIndex;
    loadLinesIntoGraph(lines, kDuplicateOffset, byIndex);
    pruneDanglingReroutes(byIndex);

    ed::ClearSelection();
    for (Node* n : byIndex)
        if (n)
            ed::SelectNode(n->getId(), true);
}

// Node context menu Reset: restores the input literals of plain NodeDef nodes, then disconnects the node.
// Dynamic-pin node types skip the literal reset; they are only disconnected.
void Scene::resetNodeToSpawnDefaults(ed::NodeId nodeId)
{
    Node* node = nodeId.AsPointer<Node>();
    if (!node)
        return;

    if (const NodeDef* def = findNodeDef(node->getTypeId());
        def && !node->isDynamic() && !node->isEventNode() && !node->isFunctionInput() &&
        !node->isFunctionOutput() && !node->isFunctionCall() && !node->isReroute() && !node->isTriggerAudio())
    {
        const auto& inputs = node->getInputPins();
        for (size_t i = 0; i < inputs.size() && i < def->inputs.size(); ++i)
        {
            Pin& pin = *inputs[i];
            const PinDef& pinDef = def->inputs[i];
            // Set dataType first: the links drained next frame must not reset the default restored here.
            pin.dataType = pinDef.type;
            pin.color = dataTypeColor(pinDef.type);
            pin.shape = pinDef.type == EDataType::Exec ? EPinShape_Flow
                      : pin.mutability != EMutableType::Readable ? EPinShape_Square
                      : EPinShape_Circle;
            pin.defaultValue = pinDef.defaultValue;
        }
    }

    for (const auto& link : m_links)
    {
        Pin* in = link->getInputId().AsPointer<Pin>();
        Pin* out = link->getOutputId().AsPointer<Pin>();
        if ((in && in->node == node) || (out && out->node == node))
            ed::DeleteLink(link->getId());
    }
}

void Scene::update(double deltaSec)
{
    ed::SetCurrentEditor(m_nodeEditorContext);
    ed::Begin("Script Editor", ImVec2(0.0, 0.0f));
    ed::GetStyle().NodePadding = ImVec4(8, 8, 8, 8);

    for (auto& node : m_nodes)
        node->update(deltaSec, m_firstFrame);

    // Applies the member edit recorded this frame, replayed on every Script Data node.
    for (auto& node : m_nodes)
    {
        if (!node->isDynamic())
            continue;
        if (const MemberEdit edit = node->takeMemberEdit(); edit.op != EMemberOp::None)
        {
            applyMemberEdit(edit);
            break;
        }
    }

    for (auto& node : m_nodes)
    {
        if (!node->isEventNode())
            continue;
        if (const MemberEdit edit = node->takeMemberEdit(); edit.op != EMemberOp::None)
        {
            applyEventEdit(edit);
            break;
        }
    }

    for (auto& node : m_nodes)
    {
        if (!node->isFunctionInput() && !node->isFunctionOutput())
            continue;
        if (const MemberEdit edit = node->takeMemberEdit(); edit.op != EMemberOp::None)
        {
            applyFunctionEdit(node.get(), edit);
            break;
        }
    }

    processInteractions();

    for (auto& link : m_links)
        link->update(deltaSec, m_firstFrame);

    // Ctrl+C / Ctrl+V. Read the mouse under ed::Suspend(): the canvas rewrites io.MousePos to local space.
    if (ed::BeginShortcut())
    {
        if (ed::AcceptCopy())
            copySelectedToClipboard();
        if (ed::AcceptPaste())
        {
            ed::Suspend();
            const ImVec2 canvasPos = ed::ScreenToCanvas(ImGui::GetMousePos());
            ed::Resume();
            pasteFromClipboard(canvasPos);
        }
        ed::EndShortcut();
    }

    // requestCopy / requestPaste from outside the frame are consumed here.
    if (m_pendingCopyRequest)
    {
        m_pendingCopyRequest = false;
        copySelectedToClipboard();
    }
    if (m_pendingPasteRequest)
    {
        m_pendingPasteRequest = false;
        ed::Suspend();
        const ImVec2 canvasPos = ed::ScreenToCanvas(ImGui::GetMousePos());
        ed::Resume();
        pasteFromClipboard(canvasPos);
    }

    // Right-click the canvas to add a node from the palette.
    ed::Suspend();
    if (ed::ShowBackgroundContextMenu())
    {
        m_pendingAddPos = ed::ScreenToCanvas(ImGui::GetMousePos());
        m_pendingAddScreenPos = ImGui::GetMousePos();
        m_pendingLinkPin = nullptr;
        m_importFunctions = scanImportableFunctions();
        ImGui::OpenPopup("AddNodePopup");
    }
    // ImGuiCond_Always keeps the popup clear of the pin or link under the click.
    ImGui::SetNextWindowPos(ImVec2(m_pendingAddScreenPos.x + 24.0f, m_pendingAddScreenPos.y), ImGuiCond_Always);
    // Left padding for the whole popup, including its submenus.
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(5.0f, 5.0f));
    if (ImGui::BeginPopup("AddNodePopup"))
    {
        const bool hadQuery = m_addNodeSearchBuf[0] != '\0';
        bool justSeededChar = false;
        if (ImGui::IsWindowAppearing())
        {
            // Clear and focus the search box as the popup opens.
            m_addNodeSearchBuf[0] = '\0';
            m_addNodeSearchSelected = 0;
            focusSearchBox();
        }
        else if (hadQuery)
        {
            // Keep focus on the search box while a query is typed. Skip re-focusing during a click on a result row.
            if (!m_addNodeSearchWasActive && !ImGui::IsAnyItemActive())
                focusSearchBox();
        }
        else
        {
            // Empty query: leave focus to ImGui's keyboard nav until the user types a letter or digit.
            ImGuiKey typedKey = ImGuiKey_None;
            for (int k = ImGuiKey_A; k <= ImGuiKey_Z && typedKey == ImGuiKey_None; ++k)
                if (ImGui::IsKeyPressed((ImGuiKey)k, false)) typedKey = (ImGuiKey)k;
            for (int k = ImGuiKey_0; k <= ImGuiKey_9 && typedKey == ImGuiKey_None; ++k)
                if (ImGui::IsKeyPressed((ImGuiKey)k, false)) typedKey = (ImGuiKey)k;

            if (typedKey != ImGuiKey_None)
            {
                // Seed the buffer with the key, since SDL sends no text for it this frame.
                if (const char c = charForTypingKey(typedKey, ImGui::GetIO().KeyShift))
                {
                    m_addNodeSearchBuf[0] = c;
                    m_addNodeSearchBuf[1] = '\0';
                    m_addNodeSearchSelected = 0;
                    justSeededChar = true;
                }
                focusSearchBox();
            }
        }
        ImGui::SetNextItemWidth(220.0f);
        const ImGuiID searchId = ImGui::GetID("##addNodeSearch");
        if (ImGui::InputText("##addNodeSearch", m_addNodeSearchBuf, sizeof(m_addNodeSearchBuf)))
            m_addNodeSearchSelected = 0; // query changed: re-highlight the top result
        // Activation selects all text, so the cursor is moved to the end after the seeded key.
        if (justSeededChar)
            if (ImGuiInputTextState* state = ImGui::GetInputTextState(searchId))
                state->ReloadUserBufAndMoveToEnd();
        m_addNodeSearchWasActive = ImGui::IsItemActive();

        // Places a node def or imports a function at the click, then closes the popup.
        auto place = [&](const NodeDef* def, const FunctionRef* funcRef)
        {
            if (def)
            {
                Node& added = addNodeOfType(def->typeId, m_pendingAddPos);
                if (added.isDynamic())
                    syncNewMemberNode(added);
                if (added.isEventNode())
                    syncNewEventNode(added);
                if (added.isTriggerAudio() && m_audioAliasesKnown)
                    syncTriggerAudioPins(added);
                autoConnectPending(added);
            }
            else if (funcRef)
                autoConnectPending(importFunction(*funcRef, m_pendingAddPos));
            ImGui::CloseCurrentPopup();
        };

        const oc::string_view search(m_addNodeSearchBuf);
        if (!search.empty())
        {
            // Flat filtered list across all categories and importable functions.
            struct Result { oc::string label; const NodeDef* def; const FunctionRef* funcRef; };
            oc::vector<Result> results;
            for (const NodeDef& def : nodeRegistry())
            {
                if (isRerouteType(def.typeId) || isFunctionCallType(def.typeId))
                    continue;
                if (containsCI(def.displayName, search) || containsCI(def.category, search))
                    results.push_back({ def.category + ": " + def.displayName, &def, nullptr });
            }
            for (const FunctionRef& ref : m_importFunctions)
                if (containsCI(ref.displayLabel, search))
                    results.push_back({ ref.displayLabel, nullptr, &ref });

            if (results.empty())
            {
                ImGui::TextDisabled("No matches");
            }
            else
            {
                if (m_addNodeSearchSelected < 0) m_addNodeSearchSelected = 0;
                if (m_addNodeSearchSelected >= (int)results.size()) m_addNodeSearchSelected = (int)results.size() - 1;

                if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) && m_addNodeSearchSelected + 1 < (int)results.size())
                    ++m_addNodeSearchSelected;
                if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) && m_addNodeSearchSelected > 0)
                    --m_addNodeSearchSelected;
                const bool confirmed = ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter);

                ImGui::BeginChild("##addNodeResults", ImVec2(260.0f, 200.0f), ImGuiChildFlags_Borders);
                bool placed = false;
                for (int i = 0; i < (int)results.size() && !placed; ++i)
                {
                    const Result& r = results[i];
                    const bool isSelected = (i == m_addNodeSearchSelected);
                    if (ImGui::Selectable(r.label.c_str(), isSelected))
                        { place(r.def, r.funcRef); placed = true; }
                    if (ImGui::IsItemHovered())
                        m_addNodeSearchSelected = i;
                    if (isSelected && confirmed)
                        { place(r.def, r.funcRef); placed = true; }
                }
                ImGui::EndChild();
            }
        }
        else
        {
            // One submenu per category, in first-seen order.
            struct Category { oc::string name; oc::vector<const NodeDef*> defs; };
            oc::vector<Category> categories;
            for (const NodeDef& def : nodeRegistry())
            {
                if (isRerouteType(def.typeId) || isFunctionCallType(def.typeId))
                    continue;
                if (categories.empty() || categories.back().name != def.category)
                    categories.push_back({ def.category, {} });
                categories.back().defs.push_back(&def);
            }

            for (const Category& category : categories)
            {
                if (ImGui::BeginMenu(category.name.c_str()))
                {
                    for (const NodeDef* def : category.defs)
                        if (ImGui::MenuItem(def->displayName.c_str()))
                            place(def, nullptr);
                    ImGui::EndMenu();
                }
            }

            // Importable functions defined in other .scr files, folded the same way.
            if (!m_importFunctions.empty() && ImGui::BeginMenu("Import Function"))
            {
                for (const FunctionRef& ref : m_importFunctions)
                    if (ImGui::MenuItem(ref.displayLabel.c_str()))
                        place(nullptr, &ref);
                ImGui::EndMenu();
            }
        }

        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();

    // A link dropped on empty canvas, with the popup closed without a pick: clean up its dangling end.
    if (!ImGui::IsPopupOpen("AddNodePopup") && m_pendingLinkPin)
    {
        pruneOrphanedReroute(m_pendingLinkPin);
        m_pendingLinkPin = nullptr;
    }

    // Right-click a node for Delete/Copy/Duplicate/Reset.
    ed::NodeId contextNodeId;
    if (ed::ShowNodeContextMenu(&contextNodeId))
    {
        m_contextNodeId = contextNodeId;
        m_nodeContextScreenPos = ImGui::GetMousePos();
        ImGui::OpenPopup("NodeContextMenu");
    }
    ImGui::SetNextWindowPos(ImVec2(m_nodeContextScreenPos.x + 24.0f, m_nodeContextScreenPos.y), ImGuiCond_Always);
    if (ImGui::BeginPopup("NodeContextMenu"))
    {
        if (ImGui::MenuItem("Delete"))
            ed::DeleteNode(m_contextNodeId); // queued; drained by processInteractions() next frame
        if (ImGui::MenuItem("Copy"))
        {
            ed::SelectNode(m_contextNodeId, true);
            copySelectedToClipboard();
        }
        if (ImGui::MenuItem("Duplicate"))
            duplicateSelection(m_contextNodeId);
        if (ImGui::MenuItem("Reset"))
            resetNodeToSpawnDefaults(m_contextNodeId);
        ImGui::EndPopup();
    }
    ed::Resume();

    if (m_firstFrame)
        ed::NavigateToContent(0.0f);

    ed::End();

    // Double-click a link to drop a reroute waypoint on it at the cursor (splits it through a draggable dot).
    if (ed::LinkId doubleClicked = ed::GetDoubleClickedLink())
        if (Link* link = doubleClicked.AsPointer<Link>())
            insertReroute(link, ed::ScreenToCanvas(ImGui::GetMousePos()));

    // Capture the clean-state baseline once the graph has rendered (node positions are now valid).
    if (!m_hasBaseline)
    {
        m_baselineState = serializeGraph();
        m_hasBaseline = true;
    }

    m_firstFrame = false;
}

bool Scene::isDirty()
{
    if (!m_hasBaseline)
        return false;
    if (m_nodeEditorContext)
        ed::SetCurrentEditor(m_nodeEditorContext);
    return serializeGraph() != m_baselineState;
}

void Scene::processInteractions()
{
    // Re-plugging: dragging a connected input redirects the drag to its source, as if it started at that output.
    auto redirectIfRewiring = [&](Pin* anchor) -> Pin*
    {
        if (anchor->type != EPinType_Input) return anchor;
        Pin* source = sourceOfInput(m_links, anchor);
        if (!source) return anchor;
        oc::erase_if(m_links, [&](const oc::unique_ptr<Link>& link)
        {
            if (link->getInputId().AsPointer<Pin>() != anchor) return false;
            source->numConnections--;
            anchor->numConnections--;
            return true;
        });
        resolveNodeTypes(anchor->node);
        ed::RedirectLinkDrag(ed::PinId(source));
        return source;
    };

    if (ed::BeginCreate())
    {
        ed::PinId pin1Id, pin2Id;
        if (ed::QueryNewLink(&pin1Id, &pin2Id))
        {
            if (pin1Id && pin2Id && pin1Id != pin2Id)
            {
                // pin1 is the pin the drag started from; pin2 is under the cursor.
                Pin* pin1 = redirectIfRewiring(pin1Id.AsPointer<Pin>());
                Pin* pin2 = pin2Id.AsPointer<Pin>();

                if (pin1->type == EPinType_Output)
                    oc::swap(pin1, pin2);

                if (pin1->type == EPinType_Input && pin2->type == EPinType_Output &&
                    pin1->numConnections == 0 && pinsCompatible(pin1, pin2))
                {
                    if (ed::AcceptNewItem())
                    {
                        pin1->numConnections++;
                        pin2->numConnections++;
                        m_links.emplace_back(oc::make_unique<Link>())->initialize(ed::PinId(pin1), ed::PinId(pin2));
                        resolveNodeTypes(pin1->node);
                        resolveNodeTypes(pin2->node);
                    }
                }
                else
                {
                    ed::RejectNewItem();
                }
            }
        }
        else
        {
            // Not over a pin: check for a rewire, and on release open the add-node popup with the dangling end kept.
            ed::PinId loosePinId;
            if (ed::QueryNewNode(&loosePinId) && loosePinId)
            {
                Pin* danglingPin = redirectIfRewiring(loosePinId.AsPointer<Pin>());
                if (ed::AcceptNewItem())
                {
                    m_pendingLinkPin = danglingPin;
                    m_pendingAddPos = ed::ScreenToCanvas(ImGui::GetMousePos());
                    m_pendingAddScreenPos = ImGui::GetMousePos();
                    m_importFunctions = scanImportableFunctions();
                    ed::Suspend();
                    ImGui::OpenPopup("AddNodePopup");
                    ed::Resume();
                }
            }
        }
    }
    ed::EndCreate();

    // Delete key: queues the selection. Only when the canvas is NOT hovered, or a stale queued entry gets replayed
    // (use-after-free). !IsAnyItemActive() keeps a Delete meant for a text field from deleting the node.
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
        !ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows) &&
        !ImGui::IsAnyItemActive() && ImGui::IsKeyPressed(ImGuiKey_Delete, false))
    {
        const int selCount = ed::GetSelectedObjectCount();
        if (selCount > 0)
        {
            oc::vector<ed::NodeId> nodeIds(selCount);
            const int nodeCount = ed::GetSelectedNodes(nodeIds.data(), selCount);
            for (int i = 0; i < nodeCount; ++i)
                ed::DeleteNode(nodeIds[i]);

            oc::vector<ed::LinkId> linkIds(selCount);
            const int linkCount = ed::GetSelectedLinks(linkIds.data(), selCount);
            for (int i = 0; i < linkCount; ++i)
                ed::DeleteLink(linkIds[i]);
        }
    }

    if (ed::BeginDelete())
    {
        ed::LinkId deletedLinkId;
        while (ed::QueryDeletedLink(&deletedLinkId))
        {
            if (ed::AcceptDeletedItem())
            {
                Link* link = deletedLinkId.AsPointer<Link>();
                if (!link)
                    continue;

                Pin* pin1 = link->getInputId().AsPointer<Pin>();
                Pin* pin2 = link->getOutputId().AsPointer<Pin>();

                // Deleting any segment of a routed connection removes the whole chain.
                if ((pin1 && pin1->node->isReroute()) || (pin2 && pin2->node->isReroute()))
                {
                    deleteRerouteChain(link);
                    continue;
                }

                if (pin1) pin1->numConnections--;
                if (pin2) pin2->numConnections--;
                Node* node1 = pin1 ? pin1->node : nullptr;
                Node* node2 = pin2 ? pin2->node : nullptr;
                oc::erase_if(m_links, [&](const oc::unique_ptr<Link>& l) { return l.get() == link; });
                resolveNodeTypes(node1);
                resolveNodeTypes(node2);
            }
        }

        ed::NodeId deletedNodeId;
        while (ed::QueryDeletedNode(&deletedNodeId))
            if (ed::AcceptDeletedItem())
                removeNode(deletedNodeId);
    }
    ed::EndDelete();
}
