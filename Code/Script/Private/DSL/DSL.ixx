export module Script:DSL;

import Core;

// ---- Symbol model (rules: Docs/Context/Script/DSLModel.md) ----

export class DSLCodeLine;

export enum class DSLType : uint16
{
	Void,
	Int,
	Float,
	String,
	Bool,
	Function,
	World,
	Entity,
	ScriptData,
	ScriptEvents,
	// Build-time sentinel for ScriptBindings' struct table ("this struct"). No DSLSymbol ever holds it.
	ThisBinding,
	FirstComponentType = 128,
	FirstStruct = 256,
	// Read-only, iterate-only view over an engine collection. Above the struct range, which it caps at 16k.
	FirstSequence = 0x4000,
	// Array of the low-bit type. One level only; the storage is engine-owned (OcArray).
	ArrayFlag = 0x8000,
};

export constexpr bool dslIsComponentType(DSLType type) { return type >= DSLType::FirstComponentType && type < DSLType::FirstStruct; }
export constexpr int dslComponentTypeIndex(DSLType type) { return static_cast<int>(type) - static_cast<int>(DSLType::FirstComponentType); }
export constexpr DSLType dslComponentType(int index) { return static_cast<DSLType>(static_cast<int>(DSLType::FirstComponentType) + index); }

export constexpr bool dslIsArrayType(DSLType type) { return (static_cast<int>(type) & static_cast<int>(DSLType::ArrayFlag)) != 0; }
export constexpr DSLType dslArrayElementType(DSLType type) { return static_cast<DSLType>(static_cast<int>(type) & ~static_cast<int>(DSLType::ArrayFlag)); }
export constexpr DSLType dslArrayOf(DSLType elementType) { return static_cast<DSLType>(static_cast<int>(elementType) | static_cast<int>(DSLType::ArrayFlag)); }

export constexpr bool dslIsSequenceType(DSLType type) { return type >= DSLType::FirstSequence && !dslIsArrayType(type); }
export constexpr int dslSequenceIndex(DSLType type) { return static_cast<int>(type) - static_cast<int>(DSLType::FirstSequence); }
export constexpr DSLType dslSequenceType(int index) { return static_cast<DSLType>(static_cast<int>(DSLType::FirstSequence) + index); }

export constexpr bool dslIsStructType(DSLType type)
{
	return type >= DSLType::FirstStruct && type < DSLType::FirstSequence && !dslIsArrayType(type);
}
export constexpr int dslStructIndex(DSLType type) { return static_cast<int>(type) - static_cast<int>(DSLType::FirstStruct); }
export constexpr DSLType dslStructType(int index) { return static_cast<DSLType>(static_cast<int>(DSLType::FirstStruct) + index); }

// Engine-object kinds are bindings: dotted into, never values, candidates or declarable types.
export inline bool dslIsEngineObjectType(DSLType type)
{
	return type == DSLType::World || type == DSLType::Entity || type == DSLType::ScriptData
		|| type == DSLType::ScriptEvents || dslIsComponentType(type) || dslIsSequenceType(type);
}

// Types with members reachable by dotting into them (struct, engine object, array).
export inline bool dslIsChainableType(DSLType type)
{
	return dslIsStructType(type) || dslIsEngineObjectType(type) || dslIsArrayType(type);
}

export enum class DSLFlowControl
{
	If,
	ElseIf,
	Else,
	While,
	For,
	ForEach,
	// Binds one value that may be absent; the block runs only when it was present.
	IfExist,
	Return,
	Break,
};
export enum class DSLOperator
{
	Assign,
	AssignAdd,
	AssignSubtract,
	AssignMultiply,
	AssignDivide,
	AssignModulus,
	Add,
	Subtract,
	Multiply,
	Divide,
	Modulus,
	Equal,
	NotEqual,
	LessThan,
	GreaterThan,
	LessThanOrEqual,
	GreaterThanOrEqual,
	And,
	Or,
};

// Range checks rely on the declaration order above.
export inline bool dslIsAssignOperator(DSLOperator op)     { return op >= DSLOperator::Assign && op <= DSLOperator::AssignModulus; }
export inline bool dslIsArithmeticOperator(DSLOperator op) { return op >= DSLOperator::Add && op <= DSLOperator::Modulus; }
export inline bool dslIsComparisonOperator(DSLOperator op) { return op >= DSLOperator::Equal && op <= DSLOperator::GreaterThanOrEqual; }
export inline bool dslIsLogicalOperator(DSLOperator op)    { return op == DSLOperator::And || op == DSLOperator::Or; }
export inline bool dslIsChainOperator(DSLOperator op)      { return dslIsArithmeticOperator(op) || dslIsLogicalOperator(op); }

export class DSLSymbol
{
public:

	~DSLSymbol() {}

	struct Constant
	{
		DSLType type;
		oc::string value;
	};
	struct TypeDeclaration
	{
		DSLType type;
	};
	struct VariableReference
	{
		DSLSymbol* declaration = nullptr;
	};
	struct VariableDeclaration
	{
		oc::string name;
		DSLSymbol* typeSymbol = nullptr;
		DSLSymbol* initialValue = nullptr; // nullptr = no initializer
		bool isRef = false;
		int numReferences = 0;
	};
	// `parameter == nullptr` is a positional argument; otherwise the named argument matched to the callee's parameter.
	struct CallArgument
	{
		DSLSymbol* parameter = nullptr;
		DSLSymbol* value = nullptr;
	};
	struct FunctionCall
	{
		DSLSymbol* functionSymbol = nullptr;
		DSLSymbol* receiver = nullptr; // nullptr = free call
		oc::vector<CallArgument> arguments;
	};
	struct FunctionDeclaration
	{
		oc::string name;
		oc::vector<DSLSymbol*> parameterVarDeclarations;
		DSLType returnType = DSLType::Void;
		bool requiresReceiver = false;
		bool isPositionalCall = false;
		// Builtin printf-style: extra positional arguments past the declared parameters. Bound-check every
		// parameterVarDeclarations[argIndex] lookup once this is set. User functions are never variadic.
		bool isVariadic = false;
		// Builtin only: calling it mutates the container it is called on. Refused while a foreach / ifexist reads
		// that container (the container mutation rule in CONTEXT.md).
		bool mutatesContainer = false;
		int numReferences = 0;
	};
	// Field meanings per control kind: see DSLModel.md (Flow control).
	struct FlowControl
	{
		DSLFlowControl control;
		DSLSymbol* condition = nullptr;
		DSLSymbol* forLoopVar = nullptr;   // For/ForEach/IfExist: -> VariableDeclaration
		DSLSymbol* forCondition = nullptr; // For: -> Expression; IfExist: the `at` key value
		DSLSymbol* forIncrement = nullptr; // For only: -> Expression
	};
	// Operands and operators are stored flat, as authored (operators[i] sits between operands[i] and operands[i+1]).
	// Precedence is applied by the transpiler; `grouped` is the only nesting. See DSLModel.md.
	struct Expression
	{
		oc::vector<DSLSymbol*> operands;
		oc::vector<DSLOperator> operators;
		bool grouped = false;
	};
	// Field access (`self.pos.x`), not a call. `type` is stamped from the member registry at author / load time.
	struct MemberAccess
	{
		DSLSymbol* receiver = nullptr;
		oc::string memberName;
		DSLType type = DSLType::Void;
	};
	struct Comment
	{
		oc::string text;
	};
	// An unfilled slot. Void = statement slot, any other type = value slot. Confirming a candidate replaces it outright.
	struct Placeholder
	{
		DSLType expectedType;
	};

	enum class SymbolType
	{
		Constant,
		TypeDeclaration,
		VariableReference,
		VariableDeclaration,
		FunctionCall,
		FunctionDeclaration,
		FlowControl,
		Expression,
		MemberAccess,
		Comment,
		Placeholder,
	};
	using Data = oc::variant<Constant, TypeDeclaration, VariableReference, VariableDeclaration, FunctionCall, FunctionDeclaration, FlowControl, Expression, MemberAccess, Comment, Placeholder>;

	SymbolType type;
	Data data;
	DSLCodeLine* line = nullptr;
};

export class DSLCodeLine
{
public:
	int scopeLevel = 0;
	int scopeId = 0;

	oc::vector<oc::unique_ptr<DSLSymbol>> symbols;

	// The defining symbol (symbols.back()). Null only for a line with no symbols, a transient state mid-edit.
	DSLSymbol* head() const { return symbols.empty() ? nullptr : symbols.back().get(); }
};

export class DSLScriptFile
{
public:
	oc::vector<oc::unique_ptr<DSLCodeLine>> lines;
};

// ---- Structural queries ----

// The type `symbol` evaluates to as a value. Void = unresolvable.
export inline DSLType dslValueType(const DSLSymbol* symbol)
{
	if (symbol == nullptr)
		return DSLType::Void;
	switch (symbol->type)
	{
	case DSLSymbol::SymbolType::Constant:
		return oc::get<DSLSymbol::Constant>(symbol->data).type;
	case DSLSymbol::SymbolType::VariableReference:
	{
		const DSLSymbol* decl = oc::get<DSLSymbol::VariableReference>(symbol->data).declaration;
		if (decl == nullptr)
			return DSLType::Void;
		const DSLSymbol* typeSymbol = oc::get<DSLSymbol::VariableDeclaration>(decl->data).typeSymbol;
		return typeSymbol != nullptr ? oc::get<DSLSymbol::TypeDeclaration>(typeSymbol->data).type : DSLType::Void;
	}
	case DSLSymbol::SymbolType::FunctionCall:
	{
		const DSLSymbol* callee = oc::get<DSLSymbol::FunctionCall>(symbol->data).functionSymbol;
		return callee != nullptr ? oc::get<DSLSymbol::FunctionDeclaration>(callee->data).returnType : DSLType::Void;
	}
	case DSLSymbol::SymbolType::Placeholder:
		return oc::get<DSLSymbol::Placeholder>(symbol->data).expectedType;
	case DSLSymbol::SymbolType::MemberAccess:
		return oc::get<DSLSymbol::MemberAccess>(symbol->data).type;
	case DSLSymbol::SymbolType::Expression:
	{
		const DSLSymbol::Expression& e = oc::get<DSLSymbol::Expression>(symbol->data);
		if (!e.operators.empty() && (dslIsComparisonOperator(e.operators[0]) || dslIsLogicalOperator(e.operators[0])))
			return DSLType::Bool;
		for (const DSLSymbol* operand : e.operands)
			if (const DSLType t = dslValueType(operand); t != DSLType::Void)
				return t;
		return DSLType::Void;
	}
	default:
		return DSLType::Void;
	}
}

// Index of `line` within file.lines, or -1 -- the raw-pointer lookup every structural edit/query starts from.
export inline int dslLineIndex(const DSLScriptFile& file, const DSLCodeLine* line)
{
	for (int i = 0; i < static_cast<int>(file.lines.size()); ++i)
		if (file.lines[i].get() == line)
			return i;
	return -1;
}

// Root declaration and dotted member path of a plain variable/member chain ("self.data.scores" -> {self, "data.scores"}).
export inline bool dslChainToRoot(const DSLSymbol* value, const DSLSymbol*& outRoot, oc::string& outPath)
{
	outPath.clear();
	while (value != nullptr && value->type == DSLSymbol::SymbolType::MemberAccess)
	{
		const DSLSymbol::MemberAccess& access = oc::get<DSLSymbol::MemberAccess>(value->data);
		outPath = outPath.empty() ? access.memberName : access.memberName + "." + outPath;
		value = access.receiver;
	}
	if (value == nullptr || value->type != DSLSymbol::SymbolType::VariableReference)
		return false;
	outRoot = oc::get<DSLSymbol::VariableReference>(value->data).declaration;
	return outRoot != nullptr;
}

// Whether `varDecl` is the element binding of a foreach / ifexist header (the only bindings that stand in for storage elsewhere).
export inline bool dslIsElementBinding(const DSLSymbol* varDecl)
{
	if (varDecl == nullptr || varDecl->line == nullptr)
		return false;
	const DSLSymbol* head = varDecl->line->head();
	if (head == nullptr || head->type != DSLSymbol::SymbolType::FlowControl)
		return false;
	const DSLSymbol::FlowControl& fc = oc::get<DSLSymbol::FlowControl>(head->data);
	return fc.forLoopVar == varDecl
		&& (fc.control == DSLFlowControl::ForEach || fc.control == DSLFlowControl::IfExist);
}

// Whether two value expressions name the SAME storage -- same root declaration, same member path.
export inline bool dslSameStorage(const DSLSymbol* a, const DSLSymbol* b)
{
	const DSLSymbol* rootA = nullptr;
	const DSLSymbol* rootB = nullptr;
	oc::string pathA, pathB;
	return dslChainToRoot(a, rootA, pathA) && dslChainToRoot(b, rootB, pathB) && rootA == rootB && pathA == pathB;
}

// First index past the block opened at headerIndex (the deeper scopeLevel lines that follow).
export inline int dslBlockEnd(const DSLScriptFile& file, int headerIndex)
{
	const int headerScopeLevel = file.lines[headerIndex]->scopeLevel;
	int i = headerIndex + 1;
	while (i < static_cast<int>(file.lines.size()) && file.lines[i]->scopeLevel > headerScopeLevel)
		++i;
	return i;
}

// Index of the block header whose body directly contains lineIndex, or -1 at top level.
export inline int dslEnclosingBlockHeader(const DSLScriptFile& file, int lineIndex)
{
	const int scope = file.lines[lineIndex]->scopeLevel;
	for (int i = lineIndex - 1; i >= 0; --i)
		if (file.lines[i]->scopeLevel < scope)
			return i;
	return -1;
}

// Whether a block header is a loop: what a `break` needs around it.
export inline bool dslIsLoopHeader(const DSLSymbol* head)
{
	if (head == nullptr || head->type != DSLSymbol::SymbolType::FlowControl)
		return false;
	const DSLFlowControl control = oc::get<DSLSymbol::FlowControl>(head->data).control;
	return control == DSLFlowControl::While || control == DSLFlowControl::For || control == DSLFlowControl::ForEach;
}

// Whether line `lineIndex` sits inside a loop, through any number of other blocks.
export inline bool dslIsInsideLoop(const DSLScriptFile& file, int lineIndex)
{
	for (int header = lineIndex >= 0 ? dslEnclosingBlockHeader(file, lineIndex) : -1; header >= 0; header = dslEnclosingBlockHeader(file, header))
		if (dslIsLoopHeader(file.lines[header]->head()))
			return true;
	return false;
}

// Index of the FunctionDeclaration header enclosing fromIndex (fromIndex itself counts), or -1.
export inline int dslEnclosingFunctionHeader(const DSLScriptFile& file, int fromIndex)
{
	for (int i = fromIndex; i >= 0; --i)
	{
		const DSLSymbol* head = file.lines[i]->head();
		if (head != nullptr && head->type == DSLSymbol::SymbolType::FunctionDeclaration)
			return i;
	}
	return -1;
}

export enum class DSLFieldVisibility : uint8
{
	Hidden,
	Private,
	Public,
};

export const char* dslFieldVisibilityName(DSLFieldVisibility visibility)
{
	switch (visibility)
	{
	case DSLFieldVisibility::Private: return "private";
	case DSLFieldVisibility::Public:  return "public";
	default:                          return "hidden";
	}
}

export inline bool dslCanExposeFieldType(DSLType type)
{
	return !dslIsArrayType(type);
}

export struct DSLDataField
{
	oc::string name;
	DSLType type;
	DSLFieldVisibility visibility = DSLFieldVisibility::Hidden;
};

export class DSL
{
public:
	oc::string filePath;
	oc::vector<oc::unique_ptr<DSLSymbol>> sidebar; // Built once by ScriptBindings; requiredComponents gates legality, not construction.
	DSLScriptFile file;
	// Component types this script REQUIRES on its entity: matched by name against ScriptBindings::componentTypeName.
	oc::vector<DSLType> requiredComponents;
	// self.data fields, in insertion order. Names are unique.
	oc::vector<DSLDataField> dataFields;
	// self.events entries; the index is the position here. Names are unique.
	oc::vector<oc::string> eventNames;
};

export inline bool dslIsComponentRequired(const DSL& document, DSLType componentType)
{
	return oc::find(document.requiredComponents.begin(), document.requiredComponents.end(), componentType)
		!= document.requiredComponents.end();
}

// The field named `name` in `fields`, or nullptr. Shared by every self.data.<name> resolution site.
export inline const DSLDataField* dslFindDataField(const oc::vector<DSLDataField>& fields, const oc::string& name)
{
	for (const DSLDataField& field : fields)
		if (field.name == name)
			return &field;
	return nullptr;
}

// Index of `name` in `names`, or -1. Shared by every self.events.<name> resolution site.
export inline int dslFindEventIndex(const oc::vector<oc::string>& names, const oc::string& name)
{
	for (size_t i = 0; i < names.size(); ++i)
		if (names[i] == name)
			return static_cast<int>(i);
	return -1;
}
