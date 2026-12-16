export module Script:ScriptLang;

import Core;
import :DSL;
import :ScriptBindings;

// The one spelling of a type / operator, shared by rendering and editing.
export const char* dslTypeName(DSLType type);
export const char* dslOperatorText(DSLOperator op);

// A mutable location a span's symbol occupies. Replacing a slot swaps its entire occupant.
export struct SlotRef
{
	enum class Kind
	{
		None,                            // not editable (e.g. an assignment's target operand, glue text)
		LineHead,                        // this line's own top-level statement symbol
		FlowControlCondition,            // -> parent is the FlowControl symbol
		CallArgumentValue,               // -> parent is the FunctionCall symbol; argIndex selects which argument
		VariableDeclarationInitialValue, // -> parent is the VariableDeclaration symbol
		FunctionReturnType,              // -> parent is the FunctionDeclaration symbol; always present/selectable
		                                 // in expanded view (rendered blank when returnType == Void), so a
		                                 // function's return type can be set or changed at any time
		IfExistKey,                      // -> parent is the IfExist FlowControl symbol: its `at <key>` value,
		                                 // separate from FlowControlCondition (the container) so the two
		                                 // re-edit independently
		ExpressionOperand,               // -> parent is the Expression (operator chain) symbol; argIndex selects
		                                 // which operand -- what in-place term replace/insert/delete acts on
	};
	Kind kind = Kind::None;
	DSLSymbol* parent = nullptr; // unused for LineHead
	DSLCodeLine* line = nullptr;
	int argIndex = -1; // CallArgumentValue / ExpressionOperand only
};

// A selectable range of a rendered line, mapped to the DSLSymbol it shows. Left to right, non-overlapping.
export struct SyntaxSpan
{
	DSLSymbol* symbol = nullptr;
	int startCol = 0;
	int endCol = 0; // exclusive
	SlotRef slot;
	int operatorIndex = -1;  // >= 0: this span is operator #N of the Expression chain
	bool groupClose = false; // the closing ')' of a parenthesized group: selects the whole group as one unit
};

// One rendered line. sourceLine is null for a synthetic `end` line, whose endOfSymbol is the block it closes.
export struct SyntaxLine
{
	DSLCodeLine* sourceLine = nullptr;
	DSLSymbol*   endOfSymbol = nullptr;
	int scopeLevel = 0;
	oc::string text;
	oc::vector<SyntaxSpan> spans;
};

// Rendered text plus a symbol-tagged span list per line. `compact` hides function parameter types and return arrows.
export class Syntax
{
public:
	// The spans carry mutable DSLSymbol* for ScriptEditor's edits.
	static oc::vector<SyntaxLine> format(DSLScriptFile& file, bool compact);

	// True if `head` opens a nested block (the following lines at scopeLevel+1 are its body).
	static bool isBlockOpener(const DSLSymbol* head);
};

export class TabGroup
{
public:
	TabGroup* parent = nullptr;
	oc::vector<TabGroup> children;
};

// One offered completion. refSymbol is the declaration a Variable / Function / Reassign candidate names.
export struct Candidate
{
	enum class Kind
	{
		KeywordIf, KeywordWhile, KeywordReturn, KeywordBreak, KeywordTrue, KeywordFalse,
		Variable, Function, DeclareType, Literal, Comparator, DeclareFunction, KeywordFor, KeywordForEach,
		KeywordIfExist,
		KeywordRef,    // "ref" -- a MODIFIER, not a pick: offered alongside the type keywords wherever a
		               // by-reference binding is allowed (a function parameter today), confirming it sets the
		               // flag and returns to the SAME stage with "ref " in the prefix, awaiting the type
		AssignOperator, Reassign,
		ArithmeticOperator, LogicalOperator,
		KeywordElseIf, KeywordElse, // offered only on a statement slot INSIDE an if/elseif branch -- confirming
		                            // grows the chain with a new branch after the enclosing one (the elseif
		                            // stages its condition first, like any if; else needs the chain else-less)
		BindingObject, // a sidebar engine-object binding ("physics", "self") -- consumable only by dotting into
		               // it: '.' (or a confirm) opens its member/function list (see receiverCandidates)
		Member,        // one MEMBER of a binding object ("pos"): refSymbol = the RECEIVER's declaration,
		               // declareType = the member's value type -- resolves to a MemberAccess
	};
	oc::string label;
	Kind kind = Kind::Variable;
	DSLSymbol* refSymbol = nullptr;
	DSLType declareType = DSLType::Void;
	DSLOperator op = DSLOperator::Equal;
	DSLSymbol* receiver = nullptr; // Function candidates from receiverCandidates: the receiver chain's ROOT
	                               // declaration (a sidebar binding or a struct-typed variable; null = free call)
	oc::string receiverPath;      // the dotted member path between the root and the call, "" for a direct
	                               // dot-call -- "pos" in `self.pos.length()`. For Kind::Member the PATH rides
	                               // in `label` instead ("pos.x"), always relative to refSymbol as the root
	bool memberWritable = true;    // Kind::Member only: the underlying BindingMember::writable -- a chainable-
	                               // only member (self.physics) refuses to resolve as a bare assignment target
	                               // in statement context (confirmCompose), it must keep dotting further in
};

// Candidate lists for the editor. typedPrefix filters case-insensitively from the start.
// excludeVariable drops a declaration from its own initializer: `float test = test` must not be offered.
export class AutoCompleteRules
{
public:
	// offerComparisonLeads: Bool slots may start with a numeric operand ("bool b = i < 5").
	static oc::vector<Candidate> candidatesFor(DSLType expectedType, const DSLCodeLine& atLine, const DSLScriptFile& file,
		const oc::vector<oc::unique_ptr<DSLSymbol>>& sidebar, const oc::vector<oc::unique_ptr<DSLSymbol>>& builtins,
		const oc::string& typedPrefix, DSLSymbol* excludeVariable = nullptr, bool offerComparisonLeads = false);

	// Any-type value slot (an if/while lead operand). No literals, unless offerLiterals (variadic extras only).
	static oc::vector<Candidate> candidatesForAnyValue(const DSLCodeLine& atLine, const DSLScriptFile& file,
		const oc::vector<oc::unique_ptr<DSLSymbol>>& sidebar, const oc::vector<oc::unique_ptr<DSLSymbol>>& builtins,
		const oc::string& typedPrefix, DSLSymbol* excludeVariable = nullptr, bool offerLiterals = false);

	// Members and functions reachable by dotting into a receiver of receiverType (a binding object or a struct).
	// receiverWritable is false below a read-only member. receiverIsRoot: component members resolve only on self itself.
	// Push / clear are not offered while an enclosing foreach / ifexist reads the same container.
	static oc::vector<Candidate> receiverCandidates(const ScriptBindings& bindings, const DSL& document, DSLSymbol* receiverDecl,
		DSLType receiverType, DSLType expectedType, bool anyValue, bool receiverWritable, bool receiverIsRoot,
		const DSLCodeLine* atLine, const DSLScriptFile& file, const oc::string& receiverPath,
		const oc::string& typedPrefix);

	// Comparison operators. equalityOnly (Entity operands) keeps just == and !=.
	static oc::vector<Candidate> comparisonOperatorCandidates(const oc::string& typedPrefix, bool equalityOnly = false);
	static bool isEqualityOnlyType(DSLType type);

	// Compound assigns for a for-loop increment (no plain =).
	static oc::vector<Candidate> compoundAssignOperatorCandidates(const oc::string& typedPrefix);

	static oc::vector<Candidate> arithmeticOperatorCandidates(const oc::string& typedPrefix);

	static oc::vector<Candidate> logicalOperatorCandidates(const oc::string& typedPrefix);

	// All assign-class operators, for replacing an existing assignment's operator.
	static oc::vector<Candidate> assignOperatorCandidates(const oc::string& typedPrefix);

	// The type a slot accepts, from its structural position (not its current occupant). Void = statement slot.
	static DSLType expectedTypeForSlot(const SlotRef& slot, const DSLScriptFile& file);

	static DSLType enclosingFunctionReturnType(const DSLCodeLine& atLine, const DSLScriptFile& file);

	// Grammar words (keywords, true / false, type names, "ctx"). A name equal to one would misparse on reload,
	// because ScriptLoader matches these words literally.
	static bool isReservedWord(const oc::string& name);

	// Whether a declaration at atLine may take `name`: no clash with a variable in scope in either direction, nor with
	// any function name. A local that shadows a function makes the function uncallable in the C++ output.
	static bool isNameInScope(const oc::string& name, const DSLCodeLine& atLine, const DSLScriptFile& file,
		const oc::vector<oc::unique_ptr<DSLSymbol>>& sidebar, const oc::vector<oc::unique_ptr<DSLSymbol>>& builtins,
		DSLSymbol* excludeVariable = nullptr);

	// Whether text is a valid literal of type. Shared with the vec2/3/4 component validation.
	static bool isValidLiteralText(DSLType type, const oc::string& text);

	// Primitive type keywords, offered wherever a type is picked.
	static oc::vector<Candidate> typeKeywordCandidates(const oc::string& typedPrefix);

	// Whether a function name is taken anywhere (builtin or user). excludeFunction ignores one user declaration.
	static bool isFunctionNameTaken(const oc::string& name, const DSLScriptFile& file, const oc::vector<oc::unique_ptr<DSLSymbol>>& builtins,
		DSLSymbol* excludeFunction = nullptr);

	// Use checks that guard deletes and type edits.
	static bool isVariableReferenced(const DSLSymbol* varDecl, const DSLScriptFile& file);
	static bool isFunctionReferenced(const DSLSymbol* funcDecl, const DSLScriptFile& file);
	// Whether any call consumes the return value (a statement-only call can change its return type freely).
	static bool isFunctionResultUsed(const DSLSymbol* funcDecl, const DSLScriptFile& file);
};
