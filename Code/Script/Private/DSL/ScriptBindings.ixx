export module Script:ScriptBindings;

import Core;
import :DSL;

// ---- Engine-exposure registry (rules and emit templates: Docs/Context/Script/Bindings.md) ----

export struct BindingParam
{
	const char* name;
	DSLType type;
	bool isRef = false;
};

export struct BindingFunc
{
	const char* name;
	DSLType returnType;
	oc::vector<BindingParam> params;
	const char* emit; // Emit template; see Bindings.md (Emit templates).
	bool isPositionalCall = false;
	bool isVariadic = false; // Printf-style: "$*" in emit expands to the extra arguments.
	// Refused while a foreach / ifexist reads the same container (a safety rule, see CONTEXT.md).
	bool mutatesContainer = false;
};

export struct BindingMember
{
	const char* name;
	DSLType type;
	oc::string emit; // Emit template, "$r" = the receiver's expression.
	bool writable = true; // false = read-only in the DSL.
	// Legal only directly on `self`: the member belongs to the script, not to the entity it is read through. See Bindings.md.
	bool selfOnly = false;
	// Void = always available; else only offered while the script requires this component. Implies selfOnly.
	DSLType requiredComponent = DSLType::Void;
};

export struct BindingStruct
{
	const char* name;    // DSL spelling
	const char* cppName; // Transpiled type
	oc::vector<BindingParam> constructorParams;
	const char* constructorEmit;
	oc::vector<BindingMember> members;
	oc::vector<BindingFunc> functions;
};

export struct EntryPointParam
{
	const char* name;
	DSLType type;
};

export struct EntryPointDef
{
	const char* name;
	oc::vector<EntryPointParam> dslParams; // Locked: the editor seeds them and refuses to change them.
	const char* cppSuffix;                 // Raw rest of the exported signature; must match dslParams.
	const char* registerMacro;
};

// The Engine section (name == nullptr) holds free calls. Other objects are reached only by dotting through self's member.
export struct BindingObject
{
	const char* name;
	DSLType type;
	bool sidebarTopLevel = true;
	oc::vector<BindingFunc> functions;
	oc::vector<BindingMember> members;
	// Sequence (iterable) and lookup (ifexist) emits: see Bindings.md. Void element/value type = not that kind.
	DSLType sequenceElementType = DSLType::Void;
	const char* sequenceCountEmit = nullptr;
	const char* sequenceAtEmit = nullptr;
	const char* sequenceBeginEmit = nullptr;
	const char* sequenceElementSetEmit = nullptr;
	const char* sequenceElementRefEmit = nullptr;

	const char* lookupRefEmit = nullptr;

	DSLType lookupKeyType = DSLType::Void;
	DSLType lookupValueType = DSLType::Void;
	const char* lookupEmit = nullptr;
	bool elementWritable = false;
	const char* elementSetEmit = nullptr;
};

export class ScriptBindings
{
public:
	// Registers a struct type. The returned DSLType is usable in any later registration.
	DSLType registerStruct(BindingStruct def);
	// Registers a binding object (name == nullptr: the Engine free-function section).
	void registerObject(BindingObject def);
	// Registers a component type and its self.<memberName> member (emit "scriptData-><memberName>", read-only).
	// componentBit must equal the engine's EComponentID bit (it orders the cached-pointer fields and the required mask).
	DSLType registerComponentType(const char* memberName, const char* typeName, int componentBit, const char* fetchEmit);
	// Registers a read-only sequence view over an engine collection (spelled "<element>[]"). Nothing is copied.
	// Emits: see Bindings.md.
	DSLType registerSequenceType(const char* name, DSLType elementType, const char* countEmit, const char* atEmit,
		const char* lookupEmit = nullptr, const char* elementSetEmit = nullptr);
	// Registers an optional value type ("<value>?"), reachable only through `ifexist`. See Bindings.md.
	DSLType registerOptionalType(const char* name, DSLType valueType, const char* lookupEmit);
	// Registers a namespace ("math.sin(x)"): a prefix for free-standing functions. See Bindings.md.
	DSLType registerNamespace(const char* name);

private:
	DSLType allocateDerivedType(const char* name, BindingObject& outObject);

public:
	// Registers a toggleable ScriptAPI entry point. See EntryPointDef.
	void registerEntryPoint(EntryPointDef def);

	// Finds a struct or component type by name (Void if none).
	DSLType typeByName(const oc::string& name) const;
	// Like typeByName, but component types only (what //@@require resolves against).
	DSLType componentTypeByName(const oc::string& name) const;

	// Builds the symbols for everything registered so far. Call once, after all registrations: later ones get no symbols.
	void build(oc::vector<oc::unique_ptr<DSLSymbol>>& sidebarOut, oc::vector<oc::unique_ptr<DSLSymbol>>& builtinsOut);

	// The full table, in registration order (built-ins first; the Engine section last among them).
	oc::span<const BindingObject> objects() const;

	// The BindingObject a receiver's engine-object type belongs to (nullptr for non-object types).
	const BindingObject* objectFor(DSLType type) const;
	// The sidebar VariableDeclaration symbol built for an object (nullptr for the Engine section).
	DSLSymbol* objectDecl(const BindingObject& object) const;
	// The reverse: which object a sidebar declaration is (nullptr if it isn't one of ours).
	const BindingObject* objectForDecl(const DSLSymbol* sidebarDecl) const;

	// The built FunctionDeclaration symbols of one object, parallel to its `functions` vector.
	oc::span<DSLSymbol* const> functionSymbols(const BindingObject& object) const;

	// The member behind a receiver type and name (nullptr if none).
	const BindingMember* findMember(DSLType receiverType, const oc::string& name) const;

	// Registered names (nullptr if `type` is not of that kind).
	const char* componentTypeName(DSLType type) const;
	const char* sequenceTypeName(DSLType type) const;
	// The "fetch off this entity" emit ($r = entity) that ifexist uses for a component type.
	const char* componentFetchEmit(DSLType type) const;
	// EComponentID bit of a component type, or -1.
	int componentBit(DSLType type) const;

	// The C++ spelling of `type`. The one mapping the transpiler and the array emit templates share.
	const char* cppTypeName(DSLType type) const;

	// ---- structs ----
	oc::span<const BindingStruct> structs() const; // every struct registered so far, in registration order
	const BindingStruct* structFor(DSLType type) const; // nullptr for non-struct types
	// The struct's own member functions' built symbols, parallel to structFor(type)->functions.
	oc::span<DSLSymbol* const> structFunctionSymbols(DSLType type) const;

	// The emit template of a built function symbol (nullptr if not a registry symbol).
	const char* emitFor(const DSLSymbol* funcDecl) const;

	// The toggleable entry points, in registration order. Needs no build().
	oc::span<const EntryPointDef> entryPoints() const;
	// `name`'s matching EntryPointDef (nullptr if `name` isn't registered).
	const EntryPointDef* entryPointFor(const oc::string& name) const;

private:
	struct BuiltObject
	{
		const BindingObject* def = nullptr;
		DSLSymbol* decl = nullptr;              // the sidebar VariableDeclaration (null for the Engine section)
		oc::vector<DSLSymbol*> functionSymbols; // parallel to def->functions
	};
	struct BuiltStruct
	{
		const BindingStruct* def = nullptr;
		DSLSymbol* constructorFunc = nullptr;    // the positional constructor builtin ("vec3(...)")
		oc::vector<DSLSymbol*> functionSymbols; // parallel to def->functions
	};

	oc::vector<BindingStruct> m_structDefs;
	oc::vector<BindingObject> m_objectDefs;
	oc::vector<const char*> m_componentTypeNames; // index N = DSLType dslComponentType(N)
	oc::vector<int> m_componentBits;              // parallel to m_componentTypeNames -- the EComponentID bit
	oc::vector<const char*> m_componentFetchEmits; // parallel too -- see componentFetchEmit
	oc::vector<const char*> m_sequenceTypeNames;  // index N = DSLType dslSequenceType(N)
	oc::vector<EntryPointDef> m_entryPointDefs;

	oc::vector<BuiltObject> m_built;
	oc::vector<BuiltStruct> m_builtStructs;     // index N = DSLType dslStructType(N)
	oc::vector<oc::pair<const DSLSymbol*, const char*>> m_emits; // function symbol -> emit template
	// Owned storage for the composed array emit templates (unique_ptr: the vector reallocates).
	oc::vector<oc::unique_ptr<oc::string>> m_arrayEmits;
};

export namespace Globals
{
	ScriptBindings scriptBindings;
}
