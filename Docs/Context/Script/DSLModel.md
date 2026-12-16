# The DSL document model

Covers: the data model every DSL layer shares (`DSLSymbol`, `DSLCodeLine`, `DSL`, `DSLType`): the ownership of symbols, the
block nesting, the per-line symbol sequences, the flat expression chains, the placeholders and the per-script data fields.
The language itself is in [DslCompiler](../DslCompiler/CONTEXT.md); the parser and the transpiler are in
[CONTEXT.md](CONTEXT.md#the-dsl-subsystem).

Code: `Code/Script/Private/DSL/DSL.ixx` (partition `:DSL`).

## Ownership

* A `DSLCodeLine::symbols` vector owns EVERY symbol of that logical line, flattened: no tree of `unique_ptr`s. Each
  sub-expression is its own entry, so the editor can select one call inside a larger expression as one entry.
* Structure is expressed only by raw `DSLSymbol*` cross-references. They point at a peer on the same line, or, for
  `VariableReference::declaration` and `FunctionCall::functionSymbol`, at an earlier line, the sidebar, or the static
  builtin registry (owned by ScriptLang / Transpiler, outside the document).
* Storage is POST-ORDER: operands and arguments come before their head, so `DSLCodeLine::head()` (`symbols.back()`) is the
  defining symbol. This is bookkeeping only. The formatter renders by walking the pointers, never the vector order.

## Per-line symbol sequences

| Line | `symbols` |
|---|---|
| variable declaration | `[VariableDeclaration]`; `initialValue` holds the initializer; its own parts are earlier peers |
| bare assignment | `[Expression]` (an assignment is exactly binary: target, value) |
| call statement | `[FunctionCall, ...nested peers]` |
| if / elseif / while | `[FlowControl{control, condition}, ...condition peers]` |
| else | `[FlowControl{control=Else}]` |
| for | loop var (its `initialValue` is the init clause), condition `Expression`, increment `Expression`, then `FlowControl{For}` |
| return value | `[FlowControl{Return, condition=value}]`; bare return and break: `condition == nullptr` |
| function header | `[FunctionDeclaration]`; parameters are `parameterVarDeclarations`, owned by this header line |

The `for` clauses and the function parameters are referenced by their dedicated fields, never found by scanning the line.

## Blocks

Nesting is expressed ONLY by `DSLCodeLine::scopeLevel`. No `end` is stored: the formatter inserts the closing `end` where the
level steps back down. "Delete this if" is one operation on its header line. Blank lines are not stored.

## Flow control

* `If`, `ElseIf`, `While`: `condition`. `Return`: its value, or null. `Else`, `Break`: nothing.
* `For`: `forLoopVar`, `forCondition`, `forIncrement`.
* `ForEach`: `forLoopVar` is the element declaration (no `initialValue`), `condition` is the sequence. No index is author-visible.
* `IfExist`: `forLoopVar` is the bound declaration, `condition` the source (a container, an optional, or the entity a
  component is fetched from), `forCondition` the `at` key (null when the lookup takes none). `isRef` on the bound
  declaration asks for a write-back (Transpiler).
* `dslIsElementBinding` is true only for the `ForEach` and `IfExist` bindings. `ref` is meaningful only on those.

## Refs and calls

* There is no `ref` symbol. `VariableDeclaration::isRef` marks a by-reference parameter. The formatter renders `ref` at the
  declaration, at a call site that targets it, and at an assignment into it.
* `CallArgument::parameter == nullptr` is a positional argument. Non-null points at the callee's parameter (named,
  order-independent). For a `ref` parameter, `value` is a `VariableReference` to the caller's receiving local.
* `FunctionDeclaration` flags:
  * `isPositionalCall`: terse builtin constructors (`vec3(0,1,0)`). The editor inserts positional slots.
  * `requiresReceiver`: component methods, reachable only by dotting into the receiver.
  * `isVariadic`: builtin printf-style. Extra arguments are positional, past the declared parameters, and only `)` or Enter
    closes the list. User functions are never variadic.
  * `mutatesContainer`: an array `push` / `clear`. See the container mutation rule in [CONTEXT.md](CONTEXT.md#the-container-mutation-rule).

## Types

`DSLType` mixes fixed kinds with ranges that grow with the registries, so adding an engine type is one registry call and no
enum edit:

| Range | Meaning |
|---|---|
| `Void`, `Int`, `Float`, `String`, `Bool`, `Function`, `World`, `Entity` | builtin kinds (`Function` is unused by the current examples) |
| `ScriptData`, `ScriptEvents` | per-document bindings: `self.data` and `self.events`; their members come from `DSL::dataFields` and `DSL::eventNames` |
| `ThisBinding` | build-time sentinel in `Code/Script/Private/DSL/ScriptBindings.cpp`, resolved by `ScriptBindings::build`. No symbol ever holds it |
| `FirstComponentType = 128` | + component-type registry index (`registerComponentType`). Members, no constructor: fetched off the entity |
| `FirstStruct = 256` | + struct registry index (vec2/vec3/vec4 are the first rows). Members, a positional constructor, methods |
| `FirstSequence = 0x4000` | + sequence index. A read-only iterate-only view over an engine collection (`self.scene.getChildren()`). No storage; the call emits its receiver. Caps structs at 16k |
| `ArrayFlag = 0x8000` | ARRAY of the low bits (`int[]`). One level only. The storage is engine-owned, reached by an `OcArray` handle |

* **Engine-object kinds** (World, Entity, ScriptData, ScriptEvents, components, sequences) are BINDINGS. They are dotted into,
  never values, never variable candidates, literal slots or declarable types.
* **Chainable types** are structs, engine objects and arrays. Autocomplete offers a non-matching member that is chainable as a
  dot-into waypoint.
* **Entity is not storable in `self.data`**, bare or as an array element. A bare field dangles when the entity dies. A
  refcounted array element would keep the entity alive silently after a forgotten push. Entities are for use within a frame;
  holding one across frames needs a generation-checked handle, which does not exist.

## Expressions

* An `Expression` is a FLAT chain: `operands[i] operators[i] operands[i+1]`, so `operators.size() == operands.size() - 1`.
  A `grouped` chain may hold one operand and no operators: authored parentheses are kept as edit anchors.
* The model has NO precedence. `1 + 2 * 3` is one chain. The transpiler applies `* / %` over `+ -`, left-associative.
  Parentheses are the only structural nesting (`grouped`).
* Every Expression's operators are one class (assign, arithmetic, comparison, logical). Edits wrap a side in a nested
  ungrouped chain instead of adding an operator of another class.
* A comparison or logical chain evaluates to `Bool`; other chains take the type of their first resolvable operand.
* Chain operators (arithmetic and logical) can be removed with their operand. The two sides of a comparison or an
  assignment cannot.

## Other symbols

* `Comment`: a whole-line `# ...` note, never a value, freely deletable. The transpiler emits it as a C++ comment.
* `Placeholder`: an unfilled slot that keeps the document compilable mid-edit. `expectedType == Void` is a statement slot,
  any other type a value slot. Confirming a candidate replaces the placeholder outright. The transpiler emits a type default.
* `numReferences` on `VariableDeclaration` and `FunctionDeclaration` is maintained by the editor. It guards rename and delete.
* `MemberAccess::type` is stamped from the member registry when the access is authored or loaded, so `dslValueType` needs no
  registry.

## Script data fields

* `DSLDataField` is one `self.data.<name>` field, serialized as one `//@@data <type> <name>` line. Its type is Int, Float,
  Bool, String, an engine struct or an array of those. Never an engine object.
* Visibility (`DSLFieldVisibility`): `Hidden` (the default) is the script's own state. `Private` shows in the editor: the
  Properties panel shows it live, and the Entity Editor authors its initial value. `Public` is declared for a future read by
  other entities; nothing implements it yet.
* Arrays cannot be exposed (`dslCanExposeFieldType`). Enforced in the SCRIPT DATA panel and again in the loader.
* Names are unique within the list. Insertion order is kept.
