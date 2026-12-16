export module UI:ScriptEditor;

import Core;
import Core.SDL;
import Script;

// The DSL editor panel ("Script Editor" window). Shows a DSLScriptFile through Syntax::format and moves a TOKEN cursor
// over its rendered spans (never a text offset). Raw SDL key events arrive via UI::handleKeyEvent, ahead of ImGui's
// capture gate. The flows, the compose rules and the edit rules are in Docs/Context/UI/ScriptEditor.md.
//
// A staged flow writes the document only at its final confirm: everything resolved before that lives in the
// m_composePrefix / m_pending* / m_condition* state, so Escape cancels with nothing written.

struct PendingExprTerm; // fwd decl -- PendingExprChain (below) needs it before PendingExprTerm needs PendingExprChain back

// One resolved arithmetic chain a staged flow holds for a value position. ops.size() == terms.size() - 1.
struct PendingExprChain
{
	oc::vector<PendingExprTerm> terms;
	oc::vector<DSLOperator> ops;
};

// One term of a composed expression: a matched candidate, a resolved call, or a parenthesized group. Transient staging data.
struct PendingExprTerm
{
	bool isGroup = false;
	Candidate candidate;                     // meaningful if !isGroup
	oc::vector<PendingExprTerm> groupTerms; // meaningful if isGroup
	oc::vector<DSLOperator> groupOps;       // meaningful if isGroup -- groupOps.size() == groupTerms.size() - 1
	oc::vector<PendingExprChain> callArgs;  // non-empty = a parameterized call's staged arguments, one FULL
	                                          // (possibly compound/nested-call) chain per callee parameter
};

// One open paren depth of the expression being composed (index 0 = top level). `ops.size() == terms.size()` means
// awaiting the next term.
struct ExprFrame
{
	oc::vector<PendingExprTerm> terms;
	oc::vector<DSLOperator> ops;
};

// One resolved term of a logical (&&/||) condition chain: a comparison or a bare bool value. Transient, like PendingExprTerm.
struct PendingLogicalTerm
{
	bool isComparison = false;
	PendingExprChain left;                       // the bare bool value when !isComparison
	DSLOperator comparator = DSLOperator::Equal; // meaningful if isComparison
	PendingExprChain right;                      // meaningful if isComparison
};

export class ScriptEditor
{
public:

	void render();
	void handleKeyEvent(const SDL_Event& evt);
	// True while focused. Global key bindings must check it: ImGui's WantCaptureKeyboard does not cover the raw-key text area.
	bool hasFocus() const { return m_hasFocus; }

	// Paths a save wrote; UI::takeScriptReloadRequests merges them into the reload queue.
	oc::vector<oc::string> takeReloadRequests()
	{
		oc::vector<oc::string> requests = oc::move(m_pendingReloadRequests);
		m_pendingReloadRequests.clear();
		return requests;
	}

	// Makes `path` the active document. No-op if empty or already open. No unsaved-changes prompt: only Save writes to disk.
	void requestOpen(const oc::string& path);

	// ---- Test surface (Code/Tools/ScriptEditorSim) ----
	// No file path behind it: a simulated Ctrl+S can never overwrite an asset.
	bool loadText(const oc::string& text, oc::string& outError);
	oc::string documentText();
	bool documentLoads(oc::string& outError);
	// The state after a key press, as text (Docs/Context/ScriptEditorSim/CONTEXT.md).
	oc::string describeState(int contextLines) const;
	oc::string describeStateShort() const;
	// Gives a loadText document a path, so a simulated Ctrl+S takes the whole save path.
	void setDocumentPath(const oc::string& path) { m_document.filePath = path; }
	void linePosition(int line, float& outX, float& outY) const;

private:

	oc::string describeCursorLine() const;
	// Whole-document text snapshots: one step per committed change. A compose is never a step.
	void trackUndo();
	void stepUndo(bool redo);
	void resetAfterDocumentReplaced();
	// Shows as an error box at the cursor until the next key press.
	void showError(oc::string message, double seconds = 8.0)
	{
		m_statusMessage = oc::move(message);
		m_statusIsError = true;
		m_errorShownAt = -1.0;
		m_errorSeconds = seconds;
	}
	void pollCompileReports();
	void setNotice(oc::string message)
	{
		m_statusMessage = oc::move(message);
		m_statusIsError = false;
	}
	void renderErrorBox();
	oc::string composeHint() const;
	bool composeHasContent() const { return !m_pendingWord.empty() || !m_composePrefix.empty(); }
	void beginMemberReassign(const Candidate& member, oc::string pendingOperator);
	void deleteCurrentStatement(); // Delete / Ctrl+X: the cursor's statement, under the same rules as Backspace on its head.

	// ---- Line selection and moving ----
	bool hasLineSelection() const { return m_selectAnchor >= 0; }
	void selectedLineRange(int& outFirst, int& outLast) const;
	bool isChainContinuationLine(int line) const; // an else / elseif header
	int blockEndLine(int line) const;   // a block header's synthetic `end`; other lines return themselves
	int statementStartLine(int line) const; // header of the block an `end` or else / elseif belongs to; else itself
	void extendLineSelection(int direction); // Shift+Up/Down: one statement at a time
	// Alt+Up/Down and mouse drag. Edits the text and reparses it, all or nothing. False = refused (the status line says why).
	bool moveSelectedLines(int direction);
	void deleteSelectedLines();
	// Rebuilds the document from (scope level, text) lines, all or nothing. False = refused (the status line says why).
	bool replaceDocumentLines(const oc::vector<oc::pair<int, oc::string>>& lines, const char* verb);
	void renderTextArea();
	void renderAutocompletePopup();
	void saveDocument(); // Writes m_document to its own filePath. Safe mid-compose: a compose never touches the document.
	// Replaces the document. On success all selection and compose state resets (old symbol pointers are dead); on failure nothing changes.
	void loadDocument(const oc::string& path);
	// Ctrl+C / Ctrl+V. Paste reparses the whole candidate document through ScriptLoader::loadFromText: a refused paste leaves it untouched.
	void copySelection();
	void pasteClipboard();
	// A fresh symbol owned by `line`; returns a raw, non-owning pointer.
	DSLSymbol* pushSymbol(DSLCodeLine& line, DSLSymbol::SymbolType type, DSLSymbol::Data data);

	void moveHorizontal(int delta);  // Left/Right, Tab/Shift-Tab (not composing): next/prev span
	void moveVertical(int delta);    // Up/Down (not composing): lands on the adjacent line's last span.
	void moveHome();
	void moveEnd();
	void clampCursor();
	void insertLineAfterCursor(); // Enter (not composing): a fresh blank statement slot after the current line
	void deleteLine(DSLCodeLine& line); // Backspace on a blank statement placeholder: remove it outright
	void deleteBlockKeepBody(DSLSymbol* headSymbol); // Backspace on an if/while keyword: remove it, keep+unindent its body
	bool attachedElseChainEmpty(const DSLSymbol* headSymbol) const; // no elseif/else chain, or every branch in it is empty
	bool isBlockBodyEmpty(const DSLSymbol* headSymbol) const; // Empty body: nothing, or one blank placeholder. Any block header.
	// Deletable body: empty, or only the `return` a return type auto-seeds.
	bool isFunctionBodyDeletable(const DSLSymbol* headSymbol) const;
	// A non-Void function's bottom `return` (the last body line before `end`) cannot be deleted; its value stays editable.
	bool isProtectedBottomReturn(const DSLCodeLine* line) const;
	// A return-type change removes every `return` line (their values were typed against the old type). A non-Void type seeds a `return` compose.
	void applyFunctionReturnChange(DSLSymbol* funcSymbol, DSLType newReturnType);
	void deleteEmptyBlock(DSLSymbol* headSymbol); // Backspace on an empty function or for header: removes it with its `end`.
	DSLSymbol* referenceHighlightTarget(DSLSymbol* symbol) const; // The declaration `symbol` refers to (itself, if it already is one), or nullptr.

	// EXPORTS: one checkbox per entry point. ON seeds the function; OFF is refused while it has a body or is called.
	DSLSymbol* findEntryFunctionHead(const char* name) const; // scopeLevel-0 FunctionDeclaration named `name`, or nullptr
	void toggleEntryFunction(const EntryPointDef& def, bool enable);
	// True if `funcDecl` is an entry point. By name only: isEntryPointName keeps other flows from taking these names.
	bool isLockedEntryFunction(const DSLSymbol* funcDecl) const;
	bool isEntryPointName(const oc::string& name) const;

	// The compose box's mode. m_composePrefix holds the resolved text, m_pendingWord the live-typed suffix.
	// Rename edits an existing declaration's name in place, so its symbol identity (and every reference) is kept.
	enum class ComposeMode
	{
		None, FilterCandidates, DeclareName, DeclareValue, Rename, ConditionLeft, ConditionOp, ConditionRight,
		FunctionDeclareName, FunctionParamType, FunctionParamName, FunctionReturnType,
		ForVarType, ForVarName, ForVarValue, ForConditionOp, ForConditionValue, ForIncrementOp, ForIncrementValue,
		ReassignValue,
		EditExpr,        // replaces a committed value's occupant, or inserts operator + term segments after it
		ReplaceOperator, // swaps one operator for another of its class (+ to *, never + to <=)
		ReturnValue,     // a `return` value, composed before the line commits
		CallArgValue,    // a call's arguments, composed one by one before the call commits
		ForConditionLeft, // the for-condition's left side, seeded with the loop variable
		ReassignOp,      // the reassignment operator (=, +=, ...); Space on the candidate skips this stage
		CommentText,     // comment text: Space is content; Enter commits
		MemberSelect,    // after '.' on a binding object or struct variable: picks a member or function
		FunctionDeclareDone,       // the parameter list is closed: Enter commits, '-' opens the return type
		FunctionDeclareReturnType, // picks the `-> type`; confirm commits the whole function
		// foreach [ref] <type> <name> in <sequence>; the sequence is filtered by sequenceYields.
		ForEachType, ForEachName, ForEachSource,
		// ifexist: foreach's shape plus an `at <key>` stage, skipped when the source takes no key.
		IfExistType, IfExistName, IfExistSource, IfExistKey,
	};

	void beginCompose();
	void refreshCandidates();
	void cancelCompose();
	// Only Enter (or a closing gesture such as a call's `)`) passes allowCommit = true. Space advances a stage but never commits.
	void confirmCompose(bool allowCommit = true);
	const Candidate* selectedCandidate() const; // the currently-highlighted candidate, or nullptr when the list is empty
	// Space on a terminal stage: completes the box to the matched candidate's full text. True if it consumed the key.
	// Not for parameterized functions (they go through tryBeginValueCallStaging).
	bool tryCompleteCandidateOnSpace();
	// Space/Tab on a terminal stage with nothing left to type: resolves the candidate as the pending term (m_exprPendingGroup). True if it acted.
	bool tryResolveCandidateOnSpace();
	// The one stage transition every staged flow uses: sets the box to `prefix` plus `pendingWord`, then rebuilds the candidates.
	void enterCompose(ComposeMode mode, oc::string prefix, oc::string pendingWord = {});
	bool hasCandidateList() const;
	void applyCandidate(const Candidate& candidate);
	DSLCodeLine* currentLineHeadOrCancel(); // the cursor's LineHead line, or cancelCompose() and nullptr
	DSLSymbol* buildValueFromCandidate(const Candidate& candidate, DSLCodeLine& line); // Variable/Function/Literal/true/false only
	// Builds the chain from `terms`, or a type-appropriate Placeholder when `terms` is empty (the confirms refuse that case).
	DSLSymbol* resolveValueOrPlaceholder(DSLType type,
		const oc::vector<PendingExprTerm>& terms, const oc::vector<DSLOperator>& ops, DSLCodeLine& line);
	DSLSymbol* buildExpressionTerm(const PendingExprTerm& term, DSLCodeLine& line);
	// Builds the flat term/op sequence verbatim (no precedence folding: the transpiler applies it at emit time).
	// A group keeps its parens, since they are the edit anchor. `terms` must be non-empty.
	DSLSymbol* buildExpressionFromTerms(const oc::vector<PendingExprTerm>& terms, const oc::vector<DSLOperator>& ops, DSLCodeLine& line);
	// True if the expression is complete (every paren closed, last term resolved). Fills outTerms/outOps; false = keep composing.
	bool exprTryFinalize(oc::vector<PendingExprTerm>& outTerms, oc::vector<DSLOperator>& outOps);
	oc::string exprBasePrefix() const; // Text before the expression: "type name = " or "name = "
	oc::string exprBasePrefixFor(ComposeMode mode) const; // exprBasePrefix for an arbitrary `mode`.
	// Lead-in text for a suspended `mode`. Capture it before the stack is saved or reset.
	oc::string chainLeadTextFor(ComposeMode mode) const;
	oc::string conditionFlowBasePrefix() const; // The text before the condition: the flow keyword, or the value mode's base.
	// The declaration built through the comparison-value handoff, excluded from ConditionLeft/Right so it cannot reference itself.
	// A reassignment target is not excluded ("b = b && ready" reads the old value).
	DSLSymbol* conditionValueExcludeVariable() const;
	// The declaration being re-edited, which a call's own arguments must not reference. Set only when widening into a committed call.
	DSLSymbol* callArgExcludeVariable() const;
	void commitBoolValue(const PendingLogicalTerm& finalTerm); // A staged comparison or logical chain as a bool value, routed by m_conditionValueReturnMode.
	oc::string exprComposePrefixFromStack() const; // Renders the stack back to text. Always assigned to m_composePrefix, never edited by hand.
	oc::string exprTermText(const PendingExprTerm& term) const;
	void applyDeclareVariable(const oc::string& name, DSLType type, const oc::vector<PendingExprTerm>& terms,
		const oc::vector<DSLOperator>& ops, DSLCodeLine& line);
	// Confirm of a re-edit (m_redeclareTarget set): renames and re-initializes the declaration in place.
	void commitRedeclare(const oc::vector<PendingExprTerm>& terms, const oc::vector<DSLOperator>& ops);
	// Commits the if/while header, or a chain's new elseif. `finalTerm` joins m_logicalTerms/m_logicalOps.
	void applyConditionalStatement(const PendingLogicalTerm& finalTerm);
	// The staged condition or bool value as one value symbol. Callers capture it before cancelCompose().
	DSLSymbol* buildStagedBool(const oc::vector<PendingLogicalTerm>& terms, const oc::vector<DSLOperator>& ops,
		const PendingLogicalTerm& finalTerm, DSLCodeLine& line);
	oc::string stagedConditionPrefix() const; // conditionFlowBasePrefix() plus the accumulated logical terms.

	// Chain stages: a staged flow's value slots are m_exprStack composes (see PendingExprChain).
	oc::string chainDisplayText(const PendingExprChain& chain) const;
	// Consumes the live compose into `out`. False = keep composing (open paren, dangling operator, or nothing typed).
	bool captureComposedChain(PendingExprChain& out);
	void restoreChainIntoCompose(const PendingExprChain& chain); // The reverse of captureComposedChain.
	// Entry into any chain-composing stage: resets the stack and restores `restore` if given. The prefix comes from exprBasePrefixFor(mode).
	void enterChainStage(ComposeMode mode, const PendingExprChain* restore = nullptr);
	DSLType composedChainPeekType() const; // The live compose's element type, without consuming it.
	bool isChainComposeMode() const;
	PendingExprChain loopVarSeedChain() const; // A one-term chain with the loop variable's sentinel candidate (see m_forBuildLoopVar).
	void applyElseStatement(DSLSymbol* chainHead, DSLCodeLine& originLine); // Appends an else after the whole chain and consumes the blank origin line.
	DSLCodeLine& insertLineAfter(DSLCodeLine& afterLine, int scopeLevel);
	DSLSymbol* seedStatementPlaceholder(DSLCodeLine& line);
	oc::string functionDeclarePrefix() const;
	// The FunctionParamType lead-in: functionDeclarePrefix() plus this parameter's `ref ` once picked.
	oc::string paramTypeStagePrefix() const;
	oc::string currentParamPrefix() const;
	bool isPendingParamNameTaken(const oc::string& name) const;
	void commitFunctionDeclaration();
	// Backspace on an empty return-type span re-opens the staged header over the existing one, peeling one parameter per press.
	void beginWidenFunctionHeader(DSLSymbol* funcSymbol);
	// Re-edit commit (m_flowEditLine set): the FunctionDeclaration and parameter symbols survive.
	// Refused while a changed signature is called, or a removed parameter is still used.
	void commitFunctionRedeclare();
	// Backspace on an empty argument edit of a committed call statement re-opens the staged CallArgValue flow. False = not applicable.
	bool tryWidenCallStatementEdit();
	// The same widening for a call value (a whole initializer or right-hand side). Calls nest to any depth; each level rebuilds its CallStage.
	bool tryWidenValueCallEdit();
	oc::string callComposePrefix() const;
	oc::string callStagePrefix() const;    // callComposePrefix, led by the suspended chain's prefix for a call value.
	DSLType currentCallParamType() const;
	void commitCallStatement();             // The last argument's confirm: commits the call line, or returns the call term to the suspended chain.
	// A parameterized function candidate opens CallArgValue on '(' / an operator / a confirm. False = not one.
	// requireTypedText stops a stray keystroke picking the default highlight; confirms pass false.
	bool tryBeginValueCallStaging(bool requireTypedText = true);
	// Dotting into a binding object or struct variable opens MemberSelect. The current mode is the return context.
	void enterMemberSelect(DSLSymbol* receiverDecl);
	void restoreMemberPath(const oc::string& dottedPath);
	// One member hop's type (Void = no such member). self.data fields come from the document; the rest from ScriptBindings.
	DSLType resolveMemberType(DSLType receiverType, const oc::string& name) const;
	// False once any hop of the MemberSelect path is read-only, since everything under one is read-only. self.data stays writable.
	bool isMemberPathWritable() const;
	// The value constraints of the current stage, which a MemberSelect entered from it filters by (Void + !anyValue = statement).
	DSLType valueContextExpectedType(ComposeMode mode, bool& outAnyValue) const;
	// Whether a statement dots into a component member of this type (self.physics and similar). Guards un-requiring it.
	bool isComponentMemberReferenced(DSLType memberType) const;
	void renderSidebarPanel();
	// Whether a statement uses self.data.<name>. Guards removing the field.
	bool isDataFieldReferenced(const oc::string& name) const;
	// Same guard for self.events.<name>.
	bool isEventReferenced(const oc::string& name) const;
	// The receiver expression for a dotted path ("pos.x" is self->pos->x). Empty path = the root reference.
	DSLSymbol* buildReceiverChain(DSLSymbol* rootDecl, const oc::string& dottedPath, DSLCodeLine& line);
	DSLSymbol* buildCallFromStagedArgs(DSLSymbol* funcSymbol, DSLSymbol* receiverDecl, const oc::string& receiverPath,
		const oc::vector<PendingExprChain>& argChains, DSLCodeLine& line);
	void restoreTermIntoBox(PendingExprTerm&& term); // Restores a term into the compose box.
	// A restored member access reopens in MemberSelect, its last segment as the typed word. False = not a member term.
	bool tryRestoreMemberTermIntoMemberSelect(const PendingExprTerm& term);
	oc::string forVarPrefix() const;
	oc::string forVarDeclPrefix() const;
	oc::string forConditionPrefix() const;
	void commitForStatement();
	// TYPE-stage lead-ins: the keyword, plus `ref ` once picked.
	oc::string forEachTypeStagePrefix() const;
	oc::string ifExistTypeStagePrefix() const;
	oc::string forEachPrefix() const;
	void commitForEachStatement(const PendingExprChain& sequence);
	// Whether `sequenceType` iterates as `elementType`: a BindingSequence (self.scene) or an array of one. Filters ForEachSource.
	bool sequenceYields(DSLType sequenceType, DSLType elementType) const;
	oc::string ifExistPrefix() const;
	oc::string ifExistKeyPrefix() const;
	// The container resolved so far (null until IfExistSource confirms). Decides whether a key stage exists.
	const BindingObject* ifExistContainer() const;
	void commitIfExistStatement(const PendingExprChain& key);
	// Re-edit half of the foreach/ifexist commits: new name and source on an existing header, keeping the bound symbol.
	void rebuildBoundHeaderSource(DSLCodeLine& line, DSLSymbol* boundVar, const oc::string& boundName,
		bool boundIsRef, const PendingExprChain& source, const PendingExprChain* key = nullptr);
	DSLType reassignTargetType() const;
	void commitReassignStatement(const oc::vector<PendingExprTerm>& terms, const oc::vector<DSLOperator>& ops);
	// Re-edit confirm (m_reassignEditExpr set): swaps only the right-hand value; target and operator are kept.
	void commitReassignInPlace(const oc::vector<PendingExprTerm>& terms, const oc::vector<DSLOperator>& ops);
	void clearLineToBlankStatement(DSLCodeLine& line); // Final Backspace of a staged flow: the line becomes a blank statement.

	// ---- In-place expression editing ----
	void beginEditExprReplace(const SyntaxSpan& span);
	void beginEditExprInsert(const SyntaxSpan& span, DSLOperator leadOp, const oc::string& anchorText);
	// Backspace on a group's `)` reopens the group for re-composing. False if an inner term cannot round-trip (the caller falls back to replace-edit).
	bool beginReopenGroup(const SyntaxSpan& span);
	void computeComposeCover(const SyntaxSpan& groupCloseSpan); // Column range of the reopened group's whole render, which the compose box replaces.
	// Backspace on an empty edit of a flow header's value re-opens its staged flow. False = not such a position or not restorable.
	bool tryWidenFlowHeaderEdit();
	// The same widening for a comparison that is a bool value: re-enters the comparison flow with the owning declaration's context.
	bool tryWidenComparisonValueEdit();
	// EditExpr's confirm: splice/wrap/replace per m_edit* state.
	void applyEditExpr(const oc::vector<PendingExprTerm>& terms, const oc::vector<DSLOperator>& ops);
	void writeSlot(const SlotRef& slot, DSLSymbol* newSymbol); // repoints the slot's owning field at newSymbol (never LineHead)
	void repointSymbol(DSLCodeLine& line, DSLSymbol* oldSymbol, DSLSymbol* newSymbol); // Every field in `line` that points at oldSymbol now points at newSymbol.
	// After an in-line edit: moves `originalHead` back to symbols.back() and drops unreachable symbols, so a replaced operand is no longer counted as a use.
	void restoreHeadAndCollect(DSLCodeLine& line, DSLSymbol* originalHead);
	void deleteChainOperand(DSLSymbol* exprSymbol, int operandIndex);   // Backspace on a term: removes it and its adjacent operator.
	void deleteChainOperator(DSLSymbol* exprSymbol, int operatorIndex); // Backspace on a chain operator: remove it + the operand AFTER it
	// Lands the cursor at the end of a committed value: the group's `)`, else the last operand.
	void selectExpressionTail(DSLSymbol* value);
	void finishChainShrink(DSLSymbol* exprSymbol, DSLSymbol* originalHead, int selectOperand); // Shared tail: unwraps a one-operand chain and lands the cursor.

	DSL m_document;
	ScriptBindings& m_bindings = Globals::scriptBindings; // The engine-exposure registry (global), also read by the loader and transpiler.
	oc::vector<oc::unique_ptr<DSLSymbol>> m_builtins; // Registry FunctionDeclarations, owned here so their pointers stay stable.
	oc::vector<SyntaxLine> m_formatted; // Rebuilt from m_document each render().
	bool m_compact = false;              // Syntax::format's compact mode. Always false.

	int m_cursorLine = 0; // index into m_formatted
	int m_cursorSpan = 0; // index into m_formatted[m_cursorLine].spans

	// Selection applied after m_formatted is rebuilt (a symbol-pointer scan in render()).
	// m_pendingSelectOperatorIndex picks an operator span of an Expression (-1 = the first span).
	// m_pendingSelectGroupClose selects a grouped Expression's closing ')'.
	DSLSymbol* m_pendingSelectTarget = nullptr;
	int m_pendingSelectOperatorIndex = -1;
	bool m_pendingSelectGroupClose = false;
	// Opens the ReturnValue compose once the cursor lands on a freshly seeded return slot.
	bool m_pendingComposeReturnValue = false;
	// >= 0: select the last span of this formatted line after the rebuild (deleteLine's landing spot), not a symbol scan.
	int m_pendingSelectLineEnd = -1;

	ComposeMode m_composeMode = ComposeMode::None;
	oc::string m_composePrefix;
	oc::string m_pendingWord;
	oc::vector<Candidate> m_candidates;
	int m_candidateSelected = 0;
	// Set by an arrow key. Only then does Space or an operator accept an untyped candidate; the untouched default is a suggestion.
	bool m_candidateNavigated = false;
	// ForConditionLeft's untouched seed: a typed character replaces it.
	bool m_forSeedFresh = false;

	struct UndoEntry
	{
		oc::string text;
		int cursorLine = 0;
		int cursorSpan = 0;
	};
	oc::vector<UndoEntry> m_undoStack;
	oc::vector<UndoEntry> m_redoStack;
	oc::string m_undoCurrentText;  // document at the last step; empty = no baseline yet
	oc::string m_savedText;        // document as on disk, for the unsaved mark
	int m_undoCursorLine = 0;      // cursor where the document last rested: a step lands here
	int m_undoCursorSpan = 0;
	bool m_undoDirty = true;       // the document may have changed since trackUndo last compared it
	oc::string m_statusMessage;
	bool m_statusIsError = false;
	double m_errorShownAt = -1.0;  // ImGui time of the box's first frame; -1 = not drawn yet
	double m_errorSeconds = 8.0;

	int m_selectAnchor = -1;       // formatted line the line selection started on; -1 = none
	enum class LineDrag { None, Select, Move };
	LineDrag m_lineDrag = LineDrag::None;
	int m_lineDragStartLine = 0;   // press point; a press that never moves is a plain click
	int m_lineDragStartSpan = 0;
	bool m_lineDragMoved = false;
	DSLType m_pendingDeclareType = DSLType::Void;
	oc::string m_pendingDeclareName;             // name resolved in the DeclareValue step
	DSLSymbol* m_renameTarget = nullptr;           // Rename: the VariableDeclaration being renamed

	// Non-null: the DeclareName/DeclareValue flow re-authors this existing declaration (commitRedeclare), so its symbol
	// keeps its identity and every VariableReference stays valid.
	DSLSymbol* m_redeclareTarget = nullptr;

	// The expression composed for a DeclareValue initializer or ReassignValue value. Reset whenever either mode is entered.
	// m_exprPendingGroup holds a ')' result until an operator or the confirm consumes it.
	oc::vector<ExprFrame> m_exprStack;
	PendingExprTerm m_exprPendingGroup;
	bool m_exprHasPendingGroup = false;

	// The variable a Reassign statement writes. m_reassignOp is its operator: `=`, or a compound one picked at ReassignOp.
	DSLSymbol* m_reassignTarget = nullptr;
	DSLOperator m_reassignOp = DSLOperator::Assign;

	// Non-null: a Reassign re-authors this existing statement. Only its right-hand value is swapped (commitReassignInPlace).
	DSLSymbol* m_reassignEditExpr = nullptr;

	// EditExpr state. m_editSlot is the edited value. m_editChainExpr is the chain to splice into (null = a standalone value,
	// replaced, or wrapped on insert). Nothing changes until applyEditExpr.
	SlotRef m_editSlot;
	DSLSymbol* m_editChainExpr = nullptr;
	int m_editOperandIndex = 0;                  // operand being replaced, or the insert-after anchor's index
	bool m_editInsert = false;                   // false: replace the anchor; true: insert after it (m_editLeadOp leads the new segment)
	DSLOperator m_editLeadOp = DSLOperator::Add;
	DSLSymbol* m_editAnchorSymbol = nullptr;     // The slot's occupant (a standalone insert wraps it).
	oc::string m_editAnchorText;                // Its rendered text, shown while inserting.
	DSLType m_editValueType = DSLType::Void;     // the chain's element type, constraining every composed term's candidates

	// The operator being swapped. Candidates come from its own class (arithmetic, comparison or assign).
	DSLSymbol* m_replaceOpExpr = nullptr;
	int m_replaceOpIndex = 0;

	// Non-null: a staged flow re-authors this existing flow-control header (entered by tryWidenFlowHeaderEdit).
	// m_flowEditLoopVar is the bound declaration (for-counter, foreach element, ifexist binding): it keeps its identity and type.
	DSLCodeLine* m_flowEditLine = nullptr;
	DSLSymbol* m_flowEditLoopVar = nullptr;

	// Column range the compose box replaces (set by beginReopenGroup). -1 = the selected span only.
	int m_composeCoverStart = -1;
	int m_composeCoverEnd = -1;

	// One level of parameterized-call argument staging. Each argument is a full chain; a nested call pushes its own level.
	struct CallStage
	{
		DSLSymbol* func = nullptr;
		DSLSymbol* receiver = nullptr;  // Root declaration of a dot-call's receiver; null = a free call.
		oc::string receiverPath;       // Dotted member path from the root to the call; empty for a direct dot-call.
		oc::vector<PendingExprChain> argChains; // confirmed arguments so far, one full chain each
		ComposeMode returnMode = ComposeMode::None; // None = a statement call (commits the line); else the mode its value returns into.
		oc::string outerLeadText;              // The suspended context's lead-in text, captured once at push.
		oc::vector<ExprFrame> savedExprStack;  // The enclosing m_exprStack, restored once this call resolves or is abandoned.
		PendingExprTerm savedPendingGroup;
		bool savedHasPendingGroup = false;
	};
	// m_callStack.back() is the level being composed. A call commits only when every argument is in; it then pops this level.
	oc::vector<CallStage> m_callStack;

	// MemberSelect state: the root declaration, the dotted path walked so far, its end type, and the mode the first '.' came from.
	// Results return to that mode. The value constraints are captured at entry.
	DSLSymbol* m_memberReceiver = nullptr;
	oc::vector<oc::string> m_memberPath;
	DSLType m_memberReceiverType = DSLType::Void;
	ComposeMode m_memberReturnMode = ComposeMode::None;
	DSLType m_memberExpectedType = DSLType::Void;
	bool m_memberAnyValue = false;

	// Non-empty: a Reassign writes this member of m_reassignTarget ("self.pos.x = ..."). commitReassignStatement builds the target.
	oc::vector<oc::string> m_reassignMemberPath;

	oc::string m_pendingFunctionName;            // FunctionDeclareName's resolved name, once confirmed
	oc::vector<DSLType> m_pendingParamTypes;     // accumulated parameter types, parallel to m_pendingParamNames
	oc::vector<oc::string> m_pendingParamNames; // accumulated parameter names, parallel to m_pendingParamTypes
	oc::vector<bool> m_pendingParamRefs;         // Parallel `ref` flags. Always false when authoring (the flow cannot create ref params).
	DSLType m_pendingParamType = DSLType::Void;    // Type of the current, not yet named, parameter.
	bool m_pendingParamRef = false;                // Restored ref flag of the current parameter.
	DSLType m_pendingReturnType = DSLType::Void;   // The staged `-> type`; Void until picked. Restored on a re-edit.

	// New for-loop staging. The loop variable does not exist until the commit, so its uses in the clauses are sentinel
	// candidates (refSymbol null, label m_forVarName), resolved via m_forBuildLoopVar.
	DSLType m_forVarType = DSLType::Void;
	oc::string m_forVarName;
	PendingExprChain m_forVarInitChain;
	PendingExprChain m_forConditionLeftChain;
	Candidate m_forConditionOpCandidate;    // Keeps .op and .label: the label re-displays on step-back.
	PendingExprChain m_forConditionValueChain;
	Candidate m_forIncrementOpCandidate;
	PendingExprChain m_forIncrementValueChain;
	DSLSymbol* m_forBuildLoopVar = nullptr; // Build time only: what the sentinels resolve to.

	// Staged foreach. The element is not in scope in its own sequence, so the sequence needs no sentinel candidates.
	DSLType m_forEachElementType = DSLType::Void;
	oc::string m_forEachElementName;
	bool m_forEachRef = false; // Binds the element by reference (write-back on assignment).

	// Staged ifexist. The container resolves before the key, since it declares the key's type (BindingObject::lookupKeyType).
	DSLType m_ifExistType = DSLType::Void;
	oc::string m_ifExistName;
	bool m_ifExistRef = false;
	PendingExprChain m_ifExistContainerChain;

	// Non-null: the condition flow authors a new elseif of the chain this head opens. Its header goes after the branch's block.
	// m_conditionOriginLine (the blank line it was typed on) is consumed at commit.
	DSLSymbol* m_conditionChainHeader = nullptr;
	DSLCodeLine* m_conditionOriginLine = nullptr;

	// Not None: the condition stages build a comparison value for this value mode ("bool b = i < 5"), not a flow header.
	// Only cancelCompose clears it.
	ComposeMode m_conditionValueReturnMode = ComposeMode::None;

	DSLFlowControl m_conditionControl = DSLFlowControl::If; // ConditionLeft/Op/Right: If, While, or a chain's new ElseIf
	PendingExprChain m_conditionLeftChain;                  // ConditionOp/Right: the resolved (possibly compound) left side

	// The &&/|| terms staged so far, joined by m_logicalOps. Cleared on every condition-flow entry.
	// Backspace at an empty ConditionLeft pops one term back open.
	oc::vector<PendingLogicalTerm> m_logicalTerms;
	oc::vector<DSLOperator> m_logicalOps;
	DSLOperator m_conditionOp = DSLOperator::Equal;         // ConditionRight: the resolved comparator

	bool m_hasFocus = false;
	bool m_built = false;

	oc::vector<oc::string> m_pendingReloadRequests;

	float m_sidebarWidth = 240.0f; // Set by the splitter between the sidebar and the text area.

	// SCRIPT DATA sidebar: the pending new-field controls, reset once added. Immediate-mode state, not part of ComposeMode.
	DSLType m_pendingDataFieldType = DSLType::Int;
	char m_pendingDataFieldName[64] = "";
	// EVENTS sidebar: the pending event name (an event has no type).
	char m_pendingEventName[64] = "";

	float m_fontScale = 1.0f;
	float m_textOriginX = 0.0f, m_textOriginY = 0.0f;
	float m_cursorScreenX = 0.0f, m_cursorScreenY = 0.0f; // current selection's screen rect, for popup placement
	float m_lineHeight = 0.0f;
};
