# Script Editor

The Script Editor panel: the DSL text editor (`ScriptEditor`), its token cursor, the staged flows that author a line, the in-place
edits of committed lines, line moves, copy / paste, undo, and the EXPORTS / SCRIPT DATA / EVENTS sidebar.

**Code:** `Code/UI/Private/ScriptEditor/ScriptEditor.ixx` (class and state), `Code/UI/Private/ScriptEditor/ScriptEditor.cpp` (the flows).

**See also:** [Panels.md](Panels.md#script-editor) (the panel's summary and typing rules), [CONTEXT.md](CONTEXT.md),
[ScriptEditorSim](../ScriptEditorSim/CONTEXT.md) (the key-driven test tool), [DslCompiler](../DslCompiler/CONTEXT.md) (the language),
[Script](../Script/CONTEXT.md) (the compile a save starts).

## Model

* **The cursor is a token, not a character offset.** The unit is the rendered span (and so the `DSLSymbol`) under the cursor.
* Raw SDL key events come through `UI::handleKeyEvent`, ahead of ImGui's capture gate, because the document view is not an ImGui
  widget. `hasFocus()` answers for the panel.
* `m_formatted` is rebuilt from `m_document` on every `render()`. A selection after an edit is found by a symbol scan
  (`m_pendingSelectTarget`, `m_pendingSelectOperatorIndex`, `m_pendingSelectGroupClose`, `m_pendingSelectLineEnd`).
* Every edit goes through the loader's model. Nothing writes text into the document that the DSL cannot represent.
* The document is never zero lines, and its first line is always a blank top-level line, so a function can be added above the first one.

## Compose and candidates

* Typing (or Backspace) on a selected span begins a COMPOSE. The live text shows inline in the span's highlight, and the candidates
  (`AutoCompleteRules`, filtered by the span's `SlotRef`) show below it.
* Space advances a stage inside the line. Only Enter, or a closing gesture such as a call's `)`, COMMITS the line
  (`confirmCompose(allowCommit)`).
* The highlighted candidate is only a suggestion. Typing toward it, an arrow key, Tab or Enter chooses it. A space, an operator or a
  separator on an empty term does not choose it (`m_candidateNavigated`).
* Confirming a plain candidate (keyword, variable, function, literal) applies at once through `applyCandidate`, which replaces the
  slot's occupant. A new call gets Placeholder arguments for each required parameter, so it always compiles.
* Escape cancels. The staged state lives in `m_composePrefix`, `m_pendingWord` and the `m_pending*` / `m_condition*` / `m_for*` /
  `m_forEach*` / `m_ifExist*` members, and the document changes only at the final commit.
* `enterCompose(mode, prefix, pendingWord)` is the one entry for a stage change. Every staged flow uses it, so Backspace step-backs
  restore the same text.
* Status line: `composeHint()` says what the stage expects. A refusal shows as an error box at the cursor (`showError`), a remark as
  a notice (`setNotice`).

## Staged flows

Each flow commits in ONE step. Escape before that leaves the document unchanged.

| Flow | Stages | Commit |
|---|---|---|
| Declare variable | type keyword (`float `), free-typed name, `=`, value | `applyDeclareVariable` |
| If / while | keyword, left operand, comparator, right operand, `&&` / `||` for more terms | `applyConditionalStatement` (replaces the statement) |
| Elseif | as If, typed inside a branch | `applyConditionalStatement` (inserts after the branch block) |
| Else | none | `applyElseStatement` (appends after the whole chain, past any elseif branches) |
| Function | top level only (`scopeLevel == 0`): name, then `type name` pairs (`,` next, `)` closes), `-` for `-> type` | `commitFunctionDeclaration` |
| For | `for ` loop variable (type, name, value), condition (left, comparator, bound), increment (`+= -= *= /= %=`, step) | `commitForStatement` |
| Foreach | `foreach [ref] <type> <name> in <sequence>`; sequence filtered by `sequenceYields` | `commitForEachStatement` |
| Ifexist | as foreach, plus an `at <key>` stage. The key stage is skipped when the container has no lookup key. | `commitIfExistStatement` |
| Reassign | `name `, operator (`ReassignOp`, reached by typing an operator over the candidate), value | `commitReassignStatement` |
| Comment | `# `, free text (Space is content) | line commit |

* The loop variable of a for-loop does not exist until commit. Its uses in the clauses are SENTINEL candidates (`m_forVarName`), resolved
  at build time through `m_forBuildLoopVar`. On a foreach / ifexist / for re-edit the variable keeps its symbol and its type.
* A return-type change is a separate slot (`SlotRef::Kind::FunctionReturnType`) and can be edited on any function. A new non-Void
  type seeds a `return` compose (`m_pendingComposeReturnValue`). The change first removes every `return` line of the function (`applyFunctionReturnChange`), since their values were typed against the old type.
* A function's parameter list and body are in the function's own header. Entry-point functions (`isEntryPointName`) cannot be declared
  or renamed through the ordinary flow.
* Rename (`Rename` mode, an existing declaration's own name) free-types the new name and edits it in place, so the symbol and every reference keep their identity.

## Expressions

* A value (declaration, reassignment, return, call argument, condition side, for-clause) is a chain: terms joined by arithmetic
  operators, with `(`...`)` groups. The composing state is `m_exprStack` (one `ExprFrame` per open paren) plus `m_exprPendingGroup`.
* An arithmetic operator (`+ - * / %`) commits the current term and starts the next. `(` is allowed only before anything is typed in
  the current term. `)` closes the innermost open group.
* `exprTryFinalize` accepts a value only when every paren is closed and the last term is complete. An open paren or a dangling operator
  cannot be committed.
* `buildExpressionFromTerms` stores the flat term / operator sequence VERBATIM. Precedence is not folded into the stored tree; the
  transpiler applies it at emit time (see DSL.ixx). A group keeps its parens, because they are the edit anchor.
* Backspace undoes one action at a time: the last operator and term, an empty `(`, or it reopens the last `)`. `m_composePrefix` is
  always rebuilt from the stack (`exprComposePrefixFromStack`), never edited by hand.
* A bool value built from comparisons and `&&` / `||` uses the same stages (`m_logicalTerms`, `m_logicalOps`, `buildStagedBool`).
  A comparison used as a value sets `m_conditionValueReturnMode`.

## Calls and members

* Typing `(` after a matched parameterized function's name starts its arguments, through the same confirm as Space.
* A parameterized call stages its arguments in `CallArgValue`. Each argument is a full chain. A call inside an argument pushes its own
  `CallStage` on `m_callStack`, and the enclosing `m_exprStack` is saved in that stage until the inner call resolves.
* `m_callStack.back()` is always the level being composed. A statement call commits when its last argument is in (`commitCallStatement`).
  A value call returns its term to the suspended chain (`CallStage::returnMode`).
* Space stops short of a fixed-arity call's last argument, so that argument cannot seal at its first term. A `ref` parameter takes a
  bare variable only. A variadic tail takes any value, literals included, and closes only on `)` or Enter.
* Typing `.` over a binding object or a struct-typed variable enters `MemberSelect` (`enterMemberSelect`). The member path is
  `m_memberPath`. Each hop's type comes from `resolveMemberType`: `self.data` fields from the document, everything else from the
  static `ScriptBindings`.
* A path through a read-only member is read-only (`isMemberPathWritable`). An unknown segment is read-only too, and fields of
  `self.data` stay writable under a read-only `data` hop. A writable member can be the target of a reassignment
  (`m_reassignMemberPath`).
* Component members (`self.physics` and similar) and `self.data` / `self.events` names are guarded from removal while a statement uses
  them (`isComponentMemberReferenced`, `isDataFieldReferenced`, `isEventReferenced`).

## Editing a committed line

Selecting a value or operator and typing begins an in-place edit. The document does not change until the confirm.

* **Value span, typed:** `EditExpr` (`beginEditExprReplace`). The new segment replaces the occupant, or splices into the surrounding
  chain (`applyEditExpr`).
* **Value span, operator typed:** `beginEditExprInsert` chains the new term after the value. Offered only when the element type is
  numeric.
* **Operator span, typed:** `ReplaceOperator` offers operators of the same class (arithmetic, comparison or assign), so `+` can become
  `*` but not `<=`.
* **Re-edit by Backspace:** an empty edit on the first value of a declaration, reassignment, condition, return or for-clause steps back
  into the staged flow with the old values restored (`tryWidenFlowHeaderEdit`, `tryWidenValueCallEdit`, `tryWidenCallStatementEdit`,
  `tryWidenComparisonValueEdit`). The re-edit keeps the symbol identity of the declaration it edits (`m_redeclareTarget`,
  `m_reassignEditExpr`, `m_flowEditLine`, `m_flowEditLoopVar`), so references stay valid.
* **Function header re-edit** (`beginWidenFunctionHeader`, `commitFunctionRedeclare`): the FunctionDeclaration symbol and the
  parameter symbols survive. The commit is refused while the function is called and the signature changed, or while a removed or
  retyped parameter is still used. A return-type change is refused only while a call uses the result.
* A group's `)` span: Backspace reopens the group (`beginReopenGroup`) only when every inner term can round-trip into compose form.
* The compose box covers the group's whole `(...)` render (`computeComposeCover`), so its text does not show twice.
* After any in-place change, `restoreHeadAndCollect` restores the line's head and drops symbols no longer reachable from it.
  Otherwise a replaced operand would still count as a use.
* `deleteChainOperand` / `deleteChainOperator` remove an operand or operator with its neighbour. A chain left with one operand is
  unwrapped (`repointSymbol`).

## Backspace and deletion

Backspace on an empty compose steps back one stage. On a committed span it deletes only where the statement kind allows it:

| Span | Result |
|---|---|
| Bare assignment, call name, return / break keyword | the line is removed (`deleteLine`) |
| Local declaration's type | the line is removed, only when `isVariableReferenced` is false |
| If / while keyword | header and `end` removed, body kept and un-nested (`deleteBlockKeepBody`), only when the attached else / elseif chain is empty (`attachedElseChainEmpty`) |
| Else / elseif keyword | that header is removed, only when its own branch is empty |
| Function / for keyword | header, body and `end` removed (`deleteEmptyBlock`), only when the body is empty. A function must also be uncalled (`isFunctionReferenced`). |
| Non-Void function's bottom `return` | refused. Its value stays editable; the function or its return type can change instead. |

* Enter (not composing) inserts a blank statement after the line (`insertLineAfterCursor`). One level deeper when the line opens a
  block. Only Enter adds lines. After a line or block is deleted, the cursor lands at the end of the line above (`m_pendingSelectLineEnd`).
* Selecting a declaration, function, call or variable outlines the other occurrences of the same target (`referenceHighlightTarget`).
  It is a read-only view.

## Line selection and moves

* A selection is whole statements. `selectedLineRange` widens the anchor and the cursor until no block is cut.
* Alt+Up / Alt+Down and a mouse drag move the statements (`moveSelectedLines`). A move edits the expanded TEXT and reparses it through
  the loader, all or nothing, so a move cannot break a reference. A function swaps with its neighbour; blank lines stay put.
* `deleteSelectedLines` works the same way.
* A mouse drag is one undo step. A refused move stops the drag.

## Copy, paste, undo

* Ctrl+C copies the line selection, or the cursor's line, as tab-indented expanded DSL text.
* Ctrl+V splices the text under the cursor (into a header's body when the cursor is on one), closes an open header with `end`, and
  reparses the whole document through `ScriptLoader::loadFromText`. A text that does not resolve is refused with the loader's error.
A header copied without its `end` pastes as an empty block, since the document cannot hold an open block.
* Undo and redo keep whole-document text snapshots (`trackUndo`, `stepUndo`). One step is one committed change. A compose is not a
  step. `m_undoCursorLine` / `m_undoCursorSpan` record where a step lands.

## Save and load

* `requestOpen(path)` is the only way a document opens. It has no unsaved-changes prompt, because every edit lives in `m_document` and
  only Save touches disk.
* `loadDocument(path)` resets every selection and compose state. On failure nothing changes.
* `saveDocument` writes to the document's own `filePath`. The path is recorded in `m_pendingReloadRequests`, and `pollCompileReports`
  reads the verdict from ScriptHost.
* Ctrl+S saves from any state, composing included. A compose never touches the document, so the file holds the committed state.
* `loadText` (the test surface) gives a document NO path, so a simulated Save cannot touch an asset.
* A failed compile shows only the compiler's error lines. Their path and line number count the generated C++, so they are dropped.

## Sidebar

* **EXPORTS:** one checkbox per `ScriptBindings::entryPoints()` entry. Checking it ON seeds the function with its locked parameters and
  one blank body line. Checking it OFF removes it, and is refused while the function has a body or is called
  (`toggleEntryFunction`).
* **SCRIPT DATA:** a field is added with the type combo and the name. Removal is refused while `self.data.<name>` is used.
Visibility is per field: Hidden (default) keeps it internal, Private or Public exposes it to the editor. Arrays cannot be exposed.
* **EVENTS:** a named On Event entry. Removal is refused while it is used.
* The Entity and Engine bindings tree shows the registry. Required components are checkboxes (`renderSidebarPanel`). Component members (`self.physics`) appear only under the root `self`; other entities are reached with `ifexist`.
