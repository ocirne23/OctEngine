module Script;

import Core;
import :DSL;
import :ScriptBindings;

namespace
{
	using ST = DSLSymbol::SymbolType;

	DSLSymbol* addSymbol(oc::vector<oc::unique_ptr<DSLSymbol>>& container, ST type, DSLSymbol::Data data)
	{
		auto symbol = oc::make_unique<DSLSymbol>();
		symbol->type = type;
		symbol->data = oc::move(data);
		DSLSymbol* ptr = symbol.get();
		container.push_back(oc::move(symbol));
		return ptr;
	}
}

DSLType ScriptBindings::registerStruct(BindingStruct def)
{
	const DSLType type = dslStructType(static_cast<int>(m_structDefs.size()));
	m_structDefs.push_back(oc::move(def));
	return type;
}

void ScriptBindings::registerObject(BindingObject def)
{
	m_objectDefs.push_back(oc::move(def));
}

DSLType ScriptBindings::registerComponentType(const char* memberName, const char* typeName, int componentBit, const char* fetchEmit)
{
	const DSLType type = dslComponentType(static_cast<int>(m_componentTypeNames.size()));
	m_componentTypeNames.push_back(typeName);
	m_componentBits.push_back(componentBit);
	m_componentFetchEmits.push_back(fetchEmit);
	// Appended to the existing "self" object, so other libraries' self members survive.
	for (BindingObject& object : m_objectDefs)
		if (object.name != nullptr && oc::string_view(object.name) == "self")
		{
			object.members.push_back({ memberName, type, "scriptData->" + oc::string(memberName),
				/*writable*/ false, /*selfOnly*/ true, /*requiredComponent*/ type });
			break;
		}
	return type;
}

// Sequence / optional / namespace types: which half of the object the caller fills tells them apart.
DSLType ScriptBindings::allocateDerivedType(const char* name, BindingObject& outObject)
{
	const DSLType type = dslSequenceType(static_cast<int>(m_sequenceTypeNames.size()));
	m_sequenceTypeNames.push_back(name);
	outObject.name = name;
	outObject.type = type;
	outObject.sidebarTopLevel = false;
	return type;
}

DSLType ScriptBindings::registerSequenceType(const char* name, DSLType elementType, const char* countEmit,
	const char* atEmit, const char* lookupEmit, const char* elementSetEmit)
{
	BindingObject object;
	const DSLType type = allocateDerivedType(name, object);
	object.sequenceElementType = elementType;
	object.sequenceCountEmit = countEmit;
	object.sequenceAtEmit = atEmit;
	if (lookupEmit != nullptr)
	{
		object.lookupKeyType = DSLType::Int;
		object.lookupValueType = elementType;
		object.lookupEmit = lookupEmit;
	}
	// Without a write-back the elements are read-only and `ref` is refused.
	if (elementSetEmit != nullptr)
	{
		object.elementWritable = true;
		object.elementSetEmit = elementSetEmit;
	}
	m_objectDefs.push_back(oc::move(object));
	return type;
}

DSLType ScriptBindings::registerOptionalType(const char* name, DSLType valueType, const char* lookupEmit)
{
	// Fills only the lookup half.
	BindingObject object;
	const DSLType type = allocateDerivedType(name, object);
	object.lookupKeyType = DSLType::Void;
	object.lookupValueType = valueType;
	object.lookupEmit = lookupEmit;
	m_objectDefs.push_back(oc::move(object));
	return type;
}

DSLType ScriptBindings::registerNamespace(const char* name)
{
	// Fills neither half; the object allocated here is discarded.
	BindingObject unused;
	return allocateDerivedType(name, unused);
}

void ScriptBindings::registerEntryPoint(EntryPointDef def)
{
	m_entryPointDefs.push_back(oc::move(def));
}

DSLType ScriptBindings::typeByName(const oc::string& name) const
{
	for (size_t i = 0; i < m_structDefs.size(); ++i)
		if (name == m_structDefs[i].name)
			return dslStructType(static_cast<int>(i));
	return componentTypeByName(name);
}

DSLType ScriptBindings::componentTypeByName(const oc::string& name) const
{
	for (size_t i = 0; i < m_componentTypeNames.size(); ++i)
		if (name == m_componentTypeNames[i])
			return dslComponentType(static_cast<int>(i));
	return DSLType::Void;
}

void ScriptBindings::build(oc::vector<oc::unique_ptr<DSLSymbol>>& sidebarOut, oc::vector<oc::unique_ptr<DSLSymbol>>& builtinsOut)
{
	if (!m_emits.empty())
	{
		assert(false && "ScriptBindings::build() called more than once");
		return;
	}

	// One FunctionDeclaration per exposed function. selfType resolves ThisBinding for struct rows only.
	auto buildFunction = [&](const char* name, DSLType returnType, const oc::vector<BindingParam>& params,
		const char* emit, bool requiresReceiver, bool isPositionalCall, DSLType selfType = DSLType::Void,
		bool isVariadic = false, bool mutatesContainer = false) -> DSLSymbol*
	{
		const auto resolveSelf = [selfType](DSLType t) { return t == DSLType::ThisBinding ? selfType : t; };
		oc::vector<DSLSymbol*> built;
		for (const BindingParam& param : params)
		{
			DSLSymbol* paramType = addSymbol(builtinsOut, ST::TypeDeclaration, DSLSymbol::TypeDeclaration{ resolveSelf(param.type) });
			built.push_back(addSymbol(builtinsOut, ST::VariableDeclaration,
				DSLSymbol::VariableDeclaration{ param.name, paramType, nullptr, param.isRef }));
		}
		DSLSymbol* funcSymbol = addSymbol(builtinsOut, ST::FunctionDeclaration, DSLSymbol::FunctionDeclaration{
			name, oc::move(built), resolveSelf(returnType), requiresReceiver, isPositionalCall, isVariadic,
			mutatesContainer });
		m_emits.emplace_back(funcSymbol, emit);
		return funcSymbol;
	};

	// Array types (T[]) get a synthetic BindingObject each. Appended before the build loop below: no pointer
	// into m_objectDefs may be held across the append.
	{
		oc::vector<DSLType> elementTypes{ DSLType::Int, DSLType::Float, DSLType::Bool, DSLType::String, DSLType::Entity };
		for (size_t i = 0; i < m_structDefs.size(); ++i)
			elementTypes.push_back(dslStructType(static_cast<int>(i)));

		for (DSLType elementType : elementTypes)
		{
			// "$r" is the handle field itself: push takes its address to create the array on first use. The element
			// type is the C++ spelling (cppTypeName), since the ABI writes through a void*.
			const oc::string elementName = cppTypeName(elementType);
			m_arrayEmits.push_back(oc::make_unique<oc::string>(
				"ocArrPush<" + elementName + ">(ctx, self, &$r, " + oc::to_string(static_cast<int>(elementType)) + ", $1)"));
			const char* pushEmit = m_arrayEmits.back()->c_str();

			BindingObject arrayObject;
			arrayObject.name = "array";
			arrayObject.type = dslArrayOf(elementType);
			arrayObject.sidebarTopLevel = false;
			arrayObject.functions = {
				{ "push",  DSLType::Void, { { "value", elementType } }, pushEmit,
					/*isPositionalCall*/ false, /*isVariadic*/ false, /*mutatesContainer*/ true },
				{ "clear", DSLType::Void, {},                           "ctx->arrayClear($r)",
					/*isPositionalCall*/ false, /*isVariadic*/ false, /*mutatesContainer*/ true },
				// Out of range is a no-op.
				{ "removeAt", DSLType::Void, { { "index", DSLType::Int } }, "ctx->arrayRemoveAt($r, $1)",
					/*isPositionalCall*/ false, /*isVariadic*/ false, /*mutatesContainer*/ true },
			};
			arrayObject.members = {
				{ "count", DSLType::Int, "ctx->arrayCount($r)", /*writable*/ false },
			};
			// Iterable: the container is resolved once (sequenceBeginEmit). Only POD elements index raw storage.
			arrayObject.sequenceElementType = elementType;
			if (elementType == DSLType::Entity || elementType == DSLType::String)
			{
				arrayObject.sequenceBeginEmit = "ctx->arrayResolve($r)";
				arrayObject.sequenceCountEmit = "ctx->arrayViewCount($r)";
				m_arrayEmits.push_back(oc::make_unique<oc::string>("ocArrViewGet<" + elementName + ">(ctx, $r, $i)"));
				arrayObject.sequenceAtEmit = m_arrayEmits.back()->c_str();
				// The ref write-back goes through the resolved view too (no source local to fall back on).
				m_arrayEmits.push_back(oc::make_unique<oc::string>("ocArrViewSet<" + elementName + ">(ctx, $r, $1, $v)"));
				arrayObject.sequenceElementSetEmit = m_arrayEmits.back()->c_str();
			}
			else
			{
				m_arrayEmits.push_back(oc::make_unique<oc::string>(
					"ctx->arraySpan($r, (int)sizeof(" + elementName + "))"));
				arrayObject.sequenceBeginEmit = m_arrayEmits.back()->c_str();
				arrayObject.sequenceCountEmit = "$r.count";
				m_arrayEmits.push_back(oc::make_unique<oc::string>(
					"static_cast<const " + elementName + "*>($r.data)[$i]"));
				arrayObject.sequenceAtEmit = m_arrayEmits.back()->c_str();
				m_arrayEmits.push_back(oc::make_unique<oc::string>(
					"static_cast<" + elementName + "*>($r.data)[$1] = $v"));
				arrayObject.sequenceElementSetEmit = m_arrayEmits.back()->c_str();
				m_arrayEmits.push_back(oc::make_unique<oc::string>(
					"static_cast<" + elementName + "*>($r.data)[$i]"));
				arrayObject.sequenceElementRefEmit = m_arrayEmits.back()->c_str();
			}

			// Indexable only through `ifexist`: the lookup's return value is the bounds check.
			arrayObject.lookupKeyType = DSLType::Int;
			arrayObject.lookupValueType = elementType;
			const bool rawElements = elementType != DSLType::Entity && elementType != DSLType::String;
			arrayObject.lookupEmit = rawElements
				? "ocArrLoad(ctx, $r, $1, $v)"
				: "ctx->arrayGet($r, $1, (int)sizeof($v), &$v)";
			if (rawElements)
			{
				m_arrayEmits.push_back(oc::make_unique<oc::string>("static_cast<" + elementName
					+ "*>(ctx->arrayElem($r, $1, (int)sizeof(" + elementName + ")))"));
				arrayObject.lookupRefEmit = m_arrayEmits.back()->c_str();
			}
			// The write-back re-resolves the handle and range-checks at write time.
			arrayObject.elementWritable = true;
			m_arrayEmits.push_back(oc::make_unique<oc::string>(rawElements
				? "ocArrStore(ctx, $r, $1, $v)"
				: "ocArrSet<" + elementName + ">(ctx, $r, $1, $v)"));
			arrayObject.elementSetEmit = m_arrayEmits.back()->c_str();
			m_objectDefs.push_back(oc::move(arrayObject));
		}
	}

	for (size_t i = 0; i < m_structDefs.size(); ++i)
	{
		const BindingStruct& def = m_structDefs[i];
		const DSLType selfType = dslStructType(static_cast<int>(i));
		BuiltStruct& built = m_builtStructs.emplace_back();
		built.def = &def;
		built.constructorFunc = buildFunction(def.name, selfType, def.constructorParams,
			def.constructorEmit, /*requiresReceiver*/ false, /*isPositionalCall*/ true, selfType);
		for (const BindingFunc& func : def.functions)
			built.functionSymbols.push_back(buildFunction(func.name, func.returnType, func.params, func.emit,
				/*requiresReceiver*/ true, func.isPositionalCall, selfType, func.isVariadic, func.mutatesContainer));
	}

	for (const BindingObject& object : m_objectDefs)
	{
		BuiltObject& built = m_built.emplace_back();
		built.def = &object;
		if (object.name != nullptr && object.sidebarTopLevel)
		{
			DSLSymbol* typeSymbol = addSymbol(sidebarOut, ST::TypeDeclaration, DSLSymbol::TypeDeclaration{ object.type });
			built.decl = addSymbol(sidebarOut, ST::VariableDeclaration, DSLSymbol::VariableDeclaration{ object.name, typeSymbol });
		}
		for (const BindingFunc& func : object.functions)
			built.functionSymbols.push_back(buildFunction(func.name, func.returnType, func.params, func.emit,
				/*requiresReceiver*/ object.name != nullptr, func.isPositionalCall, DSLType::Void, func.isVariadic,
				func.mutatesContainer));
	}
}

oc::span<const BindingObject> ScriptBindings::objects() const
{
	return m_objectDefs;
}

const BindingObject* ScriptBindings::objectFor(DSLType type) const
{
	for (const BuiltObject& built : m_built)
		if (built.def->name != nullptr && built.def->type == type)
			return built.def;
	return nullptr;
}

DSLSymbol* ScriptBindings::objectDecl(const BindingObject& object) const
{
	for (const BuiltObject& built : m_built)
		if (built.def == &object)
			return built.decl;
	return nullptr;
}

const BindingObject* ScriptBindings::objectForDecl(const DSLSymbol* sidebarDecl) const
{
	for (const BuiltObject& built : m_built)
		if (built.decl != nullptr && built.decl == sidebarDecl)
			return built.def;
	return nullptr;
}

oc::span<DSLSymbol* const> ScriptBindings::functionSymbols(const BindingObject& object) const
{
	for (const BuiltObject& built : m_built)
		if (built.def == &object)
			return built.functionSymbols;
	return {};
}

const BindingMember* ScriptBindings::findMember(DSLType receiverType, const oc::string& name) const
{
	const oc::vector<BindingMember>* members = nullptr;
	if (const BindingObject* object = objectFor(receiverType); object != nullptr)
		members = &object->members;
	else if (const BindingStruct* structDef = structFor(receiverType); structDef != nullptr)
		members = &structDef->members;
	if (members == nullptr)
		return nullptr;
	for (const BindingMember& member : *members)
		if (name == member.name)
			return &member;
	return nullptr;
}

const char* ScriptBindings::componentTypeName(DSLType type) const
{
	if (!dslIsComponentType(type))
		return nullptr;
	const int index = dslComponentTypeIndex(type);
	if (index < 0 || index >= static_cast<int>(m_componentTypeNames.size()))
		return nullptr;
	return m_componentTypeNames[index];
}

const char* ScriptBindings::componentFetchEmit(DSLType type) const
{
	if (!dslIsComponentType(type))
		return nullptr;
	const int index = dslComponentTypeIndex(type);
	if (index < 0 || index >= static_cast<int>(m_componentFetchEmits.size()))
		return nullptr;
	return m_componentFetchEmits[index];
}

const char* ScriptBindings::sequenceTypeName(DSLType type) const
{
	if (!dslIsSequenceType(type))
		return nullptr;
	const int index = dslSequenceIndex(type);
	if (index < 0 || index >= static_cast<int>(m_sequenceTypeNames.size()))
		return nullptr;
	return m_sequenceTypeNames[index];
}

int ScriptBindings::componentBit(DSLType type) const
{
	if (!dslIsComponentType(type))
		return -1;
	const int index = dslComponentTypeIndex(type);
	if (index < 0 || index >= static_cast<int>(m_componentBits.size()))
		return -1;
	return m_componentBits[index];
}

oc::span<const BindingStruct> ScriptBindings::structs() const
{
	return m_structDefs;
}

// Reads m_structDefs, not m_builtStructs: the array objects are generated before the struct loop fills that.
const char* ScriptBindings::cppTypeName(DSLType type) const
{
	// An array is an OcArray handle on the script side.
	if (dslIsArrayType(type))
		return "OcArray";
	if (dslIsStructType(type))
	{
		const int index = dslStructIndex(type);
		if (index >= 0 && index < static_cast<int>(m_structDefs.size()))
			return m_structDefs[index].cppName;
		return "/* unregistered struct */ void*";
	}
	switch (type)
	{
	case DSLType::Void:    return "void";
	case DSLType::Int:     return "int";
	case DSLType::Float:   return "float";
	case DSLType::Bool:    return "bool";
	case DSLType::String:  return "const char*";
	case DSLType::Entity:  return "Entity*";
	default: break;
	}
	// Component handles cross the ABI as void*.
	if (dslIsComponentType(type))
		return "void*";
	return "/* unsupported DSLType */ void*";
}

const BindingStruct* ScriptBindings::structFor(DSLType type) const
{
	if (!dslIsStructType(type))
		return nullptr;
	const int index = dslStructIndex(type);
	if (index < 0 || index >= static_cast<int>(m_builtStructs.size()))
		return nullptr;
	return m_builtStructs[index].def;
}

oc::span<DSLSymbol* const> ScriptBindings::structFunctionSymbols(DSLType type) const
{
	if (!dslIsStructType(type))
		return {};
	const int index = dslStructIndex(type);
	if (index < 0 || index >= static_cast<int>(m_builtStructs.size()))
		return {};
	return m_builtStructs[index].functionSymbols;
}

const char* ScriptBindings::emitFor(const DSLSymbol* funcDecl) const
{
	for (const auto& [symbol, emit] : m_emits)
		if (symbol == funcDecl)
			return emit;
	return nullptr;
}

oc::span<const EntryPointDef> ScriptBindings::entryPoints() const
{
	return m_entryPointDefs;
}

const EntryPointDef* ScriptBindings::entryPointFor(const oc::string& name) const
{
	for (const EntryPointDef& def : m_entryPointDefs)
		if (name == def.name)
			return &def;
	return nullptr;
}
