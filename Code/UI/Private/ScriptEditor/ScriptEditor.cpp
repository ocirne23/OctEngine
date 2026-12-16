module;

#include "ImguiGmf.h"

module UI;

import Core;
import File; // disk access goes through FileSystem (Core no longer exports <filesystem>)
import Core.Log;
import Core.imgui;
import Core.SDL;
import Script;
import :ScriptEditor;

using ST = DSLSymbol::SymbolType;

namespace
{
	// Maps a raw SDL keycode to the printable character it produces, or 0. Shift is applied by hand: US QWERTY only.
	char charFromKeycode(int keycode, bool shift)
	{
		if (keycode < 0x20 || keycode > 0x7E)
			return 0;
		const char c = static_cast<char>(keycode);

		if (c >= 'a' && c <= 'z')
			return shift ? static_cast<char>(c - 'a' + 'A') : c;
		if (!shift)
			return c;

		switch (c)
		{
		case '1': return '!'; case '2': return '@'; case '3': return '#'; case '4': return '$';
		case '5': return '%'; case '6': return '^'; case '7': return '&'; case '8': return '*';
		case '9': return '('; case '0': return ')';
		case '-': return '_'; case '=': return '+';
		case '[': return '{'; case ']': return '}'; case '\\': return '|';
		case ';': return ':'; case '\'': return '"';
		case ',': return '<'; case '.': return '>'; case '/': return '?';
		case '`': return '~';
		default: return c;
		}
	}

	// Other symbols are dropped while composing: the box already supplies that scaffolding (e.g. " = ").
	bool isComposeChar(char c)
	{
		return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.';
	}

	// A new variable name (DeclareName): no '.', and never a digit as the first character.
	bool isIdentifierChar(char c, bool isFirstChar)
	{
		if (c == '_')
			return true;
		if (std::isalpha(static_cast<unsigned char>(c)))
			return true;
		return std::isdigit(static_cast<unsigned char>(c)) && !isFirstChar;
	}

	// Whole-string isIdentifierChar, for the sidebar's plain text fields (no per-keystroke filter).
	bool isValidIdentifierName(const oc::string& name)
	{
		if (name.empty())
			return false;
		for (size_t i = 0; i < name.size(); ++i)
			if (!isIdentifierChar(name[i], i == 0))
				return false;
		return true;
	}

	// Characters the comparison operators (ConditionOp) are built from.
	bool isOperatorChar(char c)
	{
		return c == '<' || c == '>' || c == '=' || c == '!';
	}

	// Characters the compound-assign operators (ForIncrementOp) are built from.
	bool isAssignOperatorChar(char c)
	{
		return c == '+' || c == '-' || c == '*' || c == '/' || c == '%' || c == '=';
	}

	// Typing one of these after a matched value continues a compound expression (see the expr* helpers).
	bool isArithmeticOperatorChar(char c)
	{
		return c == '+' || c == '-' || c == '*' || c == '/' || c == '%';
	}

	DSLOperator arithmeticOperatorFromChar(char c)
	{
		switch (c)
		{
		case '+': return DSLOperator::Add;
		case '-': return DSLOperator::Subtract;
		case '*': return DSLOperator::Multiply;
		case '/': return DSLOperator::Divide;
		case '%': return DSLOperator::Modulus;
		default:  return DSLOperator::Add;
		}
	}

	// The DSLType a resolved operand builds to. Literals and bools matter for re-authored conditions
	// (tryWidenFlowHeaderEdit): the restored candidate must still pin the right side's type.
	DSLType candidateValueType(const Candidate& candidate)
	{
		if (candidate.kind == Candidate::Kind::Variable)
		{
			// A SENTINEL loop-variable candidate has no symbol yet; its type rides in declareType.
			if (candidate.refSymbol == nullptr)
				return candidate.declareType;
			const DSLSymbol::VariableDeclaration& v = oc::get<DSLSymbol::VariableDeclaration>(candidate.refSymbol->data);
			return oc::get<DSLSymbol::TypeDeclaration>(v.typeSymbol->data).type;
		}
		if (candidate.kind == Candidate::Kind::Function)
			return oc::get<DSLSymbol::FunctionDeclaration>(candidate.refSymbol->data).returnType;
		if (candidate.kind == Candidate::Kind::Literal)
			return candidate.declareType;
		if (candidate.kind == Candidate::Kind::KeywordTrue || candidate.kind == Candidate::Kind::KeywordFalse)
			return DSLType::Bool;
		if (candidate.kind == Candidate::Kind::Member)
			return candidate.declareType; // the member's own registry-stamped type (see receiverCandidates)
		return DSLType::Void;
	}

	// A Function candidate with parameters is a value term only after its arguments stage through CallArgValue.
	bool isParameterizedFunction(const Candidate& candidate)
	{
		if (candidate.kind != Candidate::Kind::Function || candidate.refSymbol == nullptr)
			return false;
		const DSLSymbol::FunctionDeclaration& f = oc::get<DSLSymbol::FunctionDeclaration>(candidate.refSymbol->data);
		// A variadic callee stages even with no parameters; its arguments close with ')' instead of a count.
		return !f.parameterVarDeclarations.empty() || f.isVariadic;
	}

	// The element type of a chain: the first resolvable term's type. Void when nothing resolves.
	DSLType chainElementType(const oc::vector<PendingExprTerm>& terms)
	{
		for (const PendingExprTerm& term : terms)
		{
			const DSLType t = term.isGroup ? chainElementType(term.groupTerms) : candidateValueType(term.candidate);
			if (t != DSLType::Void)
				return t;
		}
		return DSLType::Void;
	}

	// Guards the Bool value commits: a numeric lead (`i` in "bool b = i < 5") must never commit as the value itself.
	bool containsNonBoolTerm(const oc::vector<PendingExprTerm>& terms)
	{
		for (const PendingExprTerm& term : terms)
		{
			if (term.isGroup)
			{
				if (containsNonBoolTerm(term.groupTerms))
					return true;
			}
			else if (candidateValueType(term.candidate) != DSLType::Bool)
			{
				return true;
			}
		}
		return false;
	}

	// The fixed prefix of a condition flow, rebuilt from m_conditionControl at any stage. ElseIf only when re-authoring.
	const char* conditionKeywordPrefix(DSLFlowControl control)
	{
		if (control == DSLFlowControl::ElseIf)
			return "elseif ";
		return control == DSLFlowControl::If ? "if " : "while ";
	}

	// A line holding only an unfilled statement placeholder. Backspace removes it instead of opening it for edit.
	bool isBlankStatementLine(const SyntaxLine& line)
	{
		if (line.sourceLine == nullptr)
			return false;
		const DSLSymbol* head = line.sourceLine->head();
		return head != nullptr && head->type == ST::Placeholder && oc::get<DSLSymbol::Placeholder>(head->data).expectedType == DSLType::Void;
	}

	// isBlankStatementLine on a DSLCodeLine, for isBlockBodyEmpty. A line with no symbols counts as blank.
	bool isBlankStatementDSLLine(const DSLCodeLine& line)
	{
		const DSLSymbol* head = line.head();
		return head == nullptr
			|| (head->type == ST::Placeholder && oc::get<DSLSymbol::Placeholder>(head->data).expectedType == DSLType::Void);
	}

	// Text of a chosen candidate in the compose prefix. A Function needs its parens and <type> markers,
	// or "canJump() == true" would read as "canJump == true".
	oc::string candidateDisplayText(const Candidate& candidate)
	{
		// refSymbol is the receiver's declaration for Kind::Member.
		if (candidate.kind == Candidate::Kind::Member)
			return oc::get<DSLSymbol::VariableDeclaration>(candidate.refSymbol->data).name + "." + candidate.label;
		if (candidate.kind != Candidate::Kind::Function)
			return candidate.label;

		const DSLSymbol::FunctionDeclaration& callee = oc::get<DSLSymbol::FunctionDeclaration>(candidate.refSymbol->data);
		oc::string text = (candidate.receiver != nullptr
			? oc::get<DSLSymbol::VariableDeclaration>(candidate.receiver->data).name + "."
				+ (candidate.receiverPath.empty() ? oc::string() : candidate.receiverPath + ".")
			: oc::string())
			+ candidate.label + "(";
		for (size_t i = 0; i < callee.parameterVarDeclarations.size(); ++i)
		{
			if (i > 0)
				text += ", ";
			const DSLSymbol::VariableDeclaration& param = oc::get<DSLSymbol::VariableDeclaration>(callee.parameterVarDeclarations[i]->data);
			const DSLType paramType = oc::get<DSLSymbol::TypeDeclaration>(param.typeSymbol->data).type;
			text += "<" + oc::string(dslTypeName(paramType)) + ">";
		}
		text += ")";
		return text;
	}

	DSLType declaredTypeOf(const DSLSymbol* varDecl)
	{
		const DSLSymbol::VariableDeclaration& decl = oc::get<DSLSymbol::VariableDeclaration>(varDecl->data);
		return oc::get<DSLSymbol::TypeDeclaration>(decl.typeSymbol->data).type;
	}

	oc::string joinedMemberPath(const oc::vector<oc::string>& path)
	{
		oc::string text;
		for (const oc::string& segment : path)
			text += (text.empty() ? "" : ".") + segment;
		return text;
	}

	oc::vector<oc::string> splitMemberPath(const oc::string& dottedPath)
	{
		oc::vector<oc::string> path;
		size_t start = 0;
		while (start < dottedPath.size())
		{
			const size_t dot = dottedPath.find('.', start);
			path.push_back(dottedPath.substr(start, dot == oc::string::npos ? oc::string::npos : dot - start));
			if (dot == oc::string::npos)
				break;
			start = dot + 1;
		}
		return path;
	}

}

void ScriptEditor::clampCursor()
{
	if (m_formatted.empty())
	{
		m_cursorLine = 0;
		m_cursorSpan = 0;
		return;
	}
	m_cursorLine = oc::clamp(m_cursorLine, 0, static_cast<int>(m_formatted.size()) - 1);
	const int spanCount = static_cast<int>(m_formatted[m_cursorLine].spans.size());
	m_cursorSpan = oc::clamp(m_cursorSpan, 0, oc::max(0, spanCount - 1));
}

void ScriptEditor::moveHorizontal(int delta)
{
	if (m_formatted.empty())
		return;

	int line = m_cursorLine;
	int span = m_cursorSpan + delta;

	while (span < 0 && line > 0)
	{
		--line;
		span += static_cast<int>(m_formatted[line].spans.size());
	}
	while (line < static_cast<int>(m_formatted.size()) - 1 && span >= static_cast<int>(m_formatted[line].spans.size()))
	{
		span -= static_cast<int>(m_formatted[line].spans.size());
		++line;
	}

	m_cursorLine = line;
	m_cursorSpan = span;
	clampCursor();
}

// Up/Down land at the END of the target line, matching deleteLine's landing rule.
void ScriptEditor::moveVertical(int delta)
{
	if (m_formatted.empty())
		return;

	const int targetLine = oc::clamp(m_cursorLine + delta, 0, static_cast<int>(m_formatted.size()) - 1);
	if (targetLine == m_cursorLine)
		return;

	m_cursorLine = targetLine;
	m_cursorSpan = oc::max(0, static_cast<int>(m_formatted[targetLine].spans.size()) - 1);
}

void ScriptEditor::moveHome()
{
	m_cursorSpan = 0;
}

void ScriptEditor::moveEnd()
{
	if (m_formatted.empty())
		return;
	m_cursorSpan = static_cast<int>(m_formatted[m_cursorLine].spans.size()) - 1;
}

// Inserts an empty line after afterLine. Appends when afterLine is not found.
DSLCodeLine& ScriptEditor::insertLineAfter(DSLCodeLine& afterLine, int scopeLevel)
{
	auto& lines = m_document.file.lines;
	const int index = dslLineIndex(m_document.file, &afterLine);
	auto newLine = oc::make_unique<DSLCodeLine>();
	newLine->scopeLevel = scopeLevel;
	DSLCodeLine& ref = *newLine;
	lines.insert(index >= 0 ? lines.begin() + index + 1 : lines.end(), oc::move(newLine));
	return ref;
}

DSLSymbol* ScriptEditor::seedStatementPlaceholder(DSLCodeLine& line)
{
	auto symbol = oc::make_unique<DSLSymbol>();
	symbol->type = ST::Placeholder;
	symbol->data = DSLSymbol::Placeholder{ DSLType::Void };
	symbol->line = &line;
	DSLSymbol* ptr = symbol.get();
	line.symbols.push_back(oc::move(symbol));
	return ptr;
}

// The span under the cursor, or nullptr when the document or line is empty.
namespace
{
	const SyntaxSpan* currentSpan(const oc::vector<SyntaxLine>& formatted, int cursorLine, int cursorSpan)
	{
		if (formatted.empty() || cursorLine < 0 || cursorLine >= static_cast<int>(formatted.size()))
			return nullptr;
		const SyntaxLine& line = formatted[cursorLine];
		if (line.spans.empty())
			return nullptr;
		return &line.spans[oc::clamp(cursorSpan, 0, static_cast<int>(line.spans.size()) - 1)];
	}
}

void ScriptEditor::beginCompose()
{
	const SyntaxSpan* span = currentSpan(m_formatted, m_cursorLine, m_cursorSpan);
	if (span == nullptr)
		return;

	// A declaration's own name is always a rename, whatever slot it sits in. A name is not a value to pick.
	if (span->symbol != nullptr && span->symbol->type == ST::VariableDeclaration)
	{
		if (span->symbol->line == nullptr)
			return; // a builtin's parameter: not editable
		// Rename only at the declaration. A call site's parameter span shares the symbol and is a navigation stop only.
		if (m_formatted[m_cursorLine].sourceLine != span->symbol->line)
			return;
		// Parameters of a locked entry-point function are fixed by the ScriptAPI signature (EntryPointDef).
		if (isLockedEntryFunction(span->symbol->line->head()))
			return;
		m_renameTarget = span->symbol;
		enterCompose(ComposeMode::Rename, "");
		return;
	}

	if (span->symbol != nullptr && span->symbol->type == ST::Comment)
	{
		enterCompose(ComposeMode::CommentText, "# ", oc::get<DSLSymbol::Comment>(span->symbol->data).text);
		return;
	}

	// A function's name span renames it: call sites follow the symbol. Never a statement-slot replacement, which would dangle the parameters.
	if (span->symbol != nullptr && span->symbol->type == ST::FunctionDeclaration && span->slot.kind == SlotRef::Kind::LineHead)
	{
		// A locked entry-point name is fixed: ScriptHost looks up that exact spelling.
		if (isLockedEntryFunction(span->symbol))
			return;
		m_renameTarget = span->symbol;
		enterCompose(ComposeMode::Rename, "");
		return;
	}

	if (span->slot.kind == SlotRef::Kind::FunctionReturnType)
	{
		// Entry-point functions always return void.
		if (isLockedEntryFunction(span->symbol))
			return;
		// Only call sites that consume the result depend on the return type.
		const DSLSymbol::FunctionDeclaration& f = oc::get<DSLSymbol::FunctionDeclaration>(span->symbol->data);
		if (f.returnType != DSLType::Void && AutoCompleteRules::isFunctionResultUsed(span->symbol, m_document.file))
			return;
		// "-> " is part of the box only when the type is blank; otherwise the line already shows it.
		enterCompose(ComposeMode::FunctionReturnType, (f.returnType == DSLType::Void) ? "-> " : "");
		return;
	}

	if (span->slot.kind == SlotRef::Kind::None)
		return; // this span isn't an editable position

	// A statement slot composes against the statement candidates. A value slot starts an in-place expression edit.
	if (span->slot.kind == SlotRef::Kind::LineHead)
		enterCompose(ComposeMode::FilterCandidates, "");
	else
		beginEditExprReplace(*span);
}

void ScriptEditor::refreshCandidates()
{
	m_candidateNavigated = false;

	// Sidebar binding objects (just "self") are offered where a dot-into makes sense, never as bare values (see receiverCandidates).
	auto appendBindingObjects = [&]()
	{
		for (const oc::unique_ptr<DSLSymbol>& s : m_document.sidebar)
		{
			if (s->type != ST::VariableDeclaration)
				continue;
			const BindingObject* object = m_bindings.objectForDecl(s.get());
			if (object == nullptr)
				continue;
			const oc::string label = object->name;
			if (m_pendingWord.size() > label.size())
				continue;
			bool matches = true;
			for (size_t i = 0; i < m_pendingWord.size() && matches; ++i)
				matches = std::tolower(static_cast<unsigned char>(label[i])) == std::tolower(static_cast<unsigned char>(m_pendingWord[i]));
			if (!matches)
				continue;
			// Skip a name already listed as a plain value candidate: one entry per name.
			if (oc::any_of(m_candidates.begin(), m_candidates.end(),
				[&](const Candidate& existing) { return existing.label == label; }))
				continue;
			Candidate c{ label, Candidate::Kind::BindingObject, s.get() };
			if (label.size() == m_pendingWord.size())
				m_candidates.insert(m_candidates.begin(), oc::move(c));
			else
				m_candidates.push_back(oc::move(c));
		}
	};

	// The in-place modes anchor to state captured at entry, not to the current span (which may carry no slot).
	if (m_composeMode == ComposeMode::ReplaceOperator)
	{
		const DSLSymbol::Expression& replaceChain = oc::get<DSLSymbol::Expression>(m_replaceOpExpr->data);
		const DSLOperator current = replaceChain.operators[m_replaceOpIndex];
		// Equality-only operand types (Entity) offer just == and !=.
		const bool equalityOnly = m_replaceOpIndex < static_cast<int>(replaceChain.operands.size())
			&& AutoCompleteRules::isEqualityOnlyType(dslValueType(replaceChain.operands[m_replaceOpIndex]));
		m_candidates = dslIsComparisonOperator(current) ? AutoCompleteRules::comparisonOperatorCandidates(m_pendingWord, equalityOnly)
			: dslIsAssignOperator(current) ? AutoCompleteRules::assignOperatorCandidates(m_pendingWord)
			: dslIsLogicalOperator(current) ? AutoCompleteRules::logicalOperatorCandidates(m_pendingWord)
			: AutoCompleteRules::arithmeticOperatorCandidates(m_pendingWord);
		m_candidateSelected = 0;
		return;
	}
	if (m_composeMode == ComposeMode::MemberSelect)
	{
		// memberLine is null when the cursor is not on a slot.
		const SyntaxSpan* memberSpan = currentSpan(m_formatted, m_cursorLine, m_cursorSpan);
		const DSLCodeLine* memberLine = (memberSpan != nullptr) ? memberSpan->slot.line : nullptr;
		m_candidates = AutoCompleteRules::receiverCandidates(m_bindings, m_document, m_memberReceiver, m_memberReceiverType,
			m_memberExpectedType, m_memberAnyValue, isMemberPathWritable(), m_memberPath.empty(),
			memberLine, m_document.file, joinedMemberPath(m_memberPath), m_pendingWord);
		m_candidateSelected = 0;
		return;
	}
	if (m_composeMode == ComposeMode::EditExpr)
	{
		if (m_editSlot.line == nullptr)
			return;
		// Self-reference exclusion: a declaration's own name is not a candidate inside its initializer ("int a = |a|").
		DSLSymbol* editLineHead = m_editSlot.line->head();
		DSLSymbol* excludeVariable = (editLineHead != nullptr && editLineHead->type == ST::VariableDeclaration) ? editLineHead : nullptr;
		m_candidates = (m_editValueType == DSLType::Void)
			? AutoCompleteRules::candidatesForAnyValue(*m_editSlot.line, m_document.file, m_document.sidebar, m_builtins, m_pendingWord, excludeVariable)
			: AutoCompleteRules::candidatesFor(m_editValueType, *m_editSlot.line, m_document.file, m_document.sidebar, m_builtins, m_pendingWord, excludeVariable, /*offerComparisonLeads*/ true);
		appendBindingObjects();
		m_candidateSelected = 0;
		return;
	}

	const SyntaxSpan* span = currentSpan(m_formatted, m_cursorLine, m_cursorSpan);
	if (span == nullptr || span->slot.line == nullptr)
		return;
	DSLCodeLine& atLine = *span->slot.line;

	// A staged for-loop variable has no symbol yet: it is offered as a SENTINEL candidate (refSymbol null, see m_forBuildLoopVar).
	auto injectLoopVarCandidate = [&](DSLType expectedType)
	{
		if (m_flowEditLoopVar != nullptr || m_forVarName.empty())
			return;
		if (expectedType != DSLType::Void && expectedType != m_forVarType)
			return;
		if (m_pendingWord.size() > m_forVarName.size())
			return;
		for (size_t i = 0; i < m_pendingWord.size(); ++i)
			if (std::tolower(static_cast<unsigned char>(m_forVarName[i])) != std::tolower(static_cast<unsigned char>(m_pendingWord[i])))
				return;
		m_candidates.insert(m_candidates.begin(), Candidate{ m_forVarName, Candidate::Kind::Variable, nullptr, m_forVarType });
	};
	// Mid-chain terms lock to the chain's element type. Void: nothing composed yet.
	const DSLType liveChainType = (!m_exprStack.empty() && !m_exprStack[0].terms.empty())
		? chainElementType(m_exprStack[0].terms) : DSLType::Void;

	switch (m_composeMode)
	{
	case ComposeMode::FilterCandidates:
		// Statement slots only: value slots route to EditExpr (see beginCompose).
		m_candidates = AutoCompleteRules::candidatesFor(DSLType::Void, atLine, m_document.file, m_document.sidebar, m_builtins, m_pendingWord);
		break;
	case ComposeMode::DeclareValue:
		// Every term is constrained to the declared type. A re-authored declaration cannot offer itself (m_redeclareTarget).
		m_candidates = AutoCompleteRules::candidatesFor(m_pendingDeclareType, atLine, m_document.file, m_document.sidebar, m_builtins, m_pendingWord, m_redeclareTarget, /*offerComparisonLeads*/ true);
		break;
	case ComposeMode::ConditionLeft:
	{
		// Excludes the declaration being built through a suspended value handoff (conditionValueExcludeVariable).
		DSLSymbol* excludeVariable = conditionValueExcludeVariable();
		m_candidates = (liveChainType == DSLType::Void)
			? AutoCompleteRules::candidatesForAnyValue(atLine, m_document.file, m_document.sidebar, m_builtins, m_pendingWord, excludeVariable)
			: AutoCompleteRules::candidatesFor(liveChainType, atLine, m_document.file, m_document.sidebar, m_builtins, m_pendingWord, excludeVariable);
		break;
	}
	case ComposeMode::ConditionOp:
		// An Entity left side offers only equality operators (isEqualityOnlyType).
		m_candidates = AutoCompleteRules::comparisonOperatorCandidates(m_pendingWord,
			AutoCompleteRules::isEqualityOnlyType(chainElementType(m_conditionLeftChain.terms)));
		break;
	case ComposeMode::ConditionRight:
		// Constrained to the left side's type.
		m_candidates = AutoCompleteRules::candidatesFor(chainElementType(m_conditionLeftChain.terms), atLine, m_document.file, m_document.sidebar, m_builtins, m_pendingWord, conditionValueExcludeVariable());
		break;
	case ComposeMode::ForConditionLeft:
		m_candidates = (liveChainType == DSLType::Void)
			? AutoCompleteRules::candidatesForAnyValue(atLine, m_document.file, m_document.sidebar, m_builtins, m_pendingWord)
			: AutoCompleteRules::candidatesFor(liveChainType, atLine, m_document.file, m_document.sidebar, m_builtins, m_pendingWord);
		injectLoopVarCandidate(liveChainType);
		break;
	case ComposeMode::FunctionParamType:
		m_candidates = AutoCompleteRules::typeKeywordCandidates(m_pendingWord);
		// Also "ref" (an out parameter, a C++ `T&`): offered only while unset, and picking it returns here for the type.
		if (!m_pendingParamRef)
		{
			Candidate refKeyword{ "ref", Candidate::Kind::KeywordRef };
			if (m_pendingWord.empty() || refKeyword.label.compare(0, m_pendingWord.size(), m_pendingWord) == 0)
				m_candidates.push_back(oc::move(refKeyword));
		}
		break;
	case ComposeMode::FunctionReturnType:
	{
		m_candidates = AutoCompleteRules::typeKeywordCandidates(m_pendingWord);
		// "void" removes the return type. A fresh declaration says void by omitting the arrow instead.
		Candidate voidKeyword{ dslTypeName(DSLType::Void), Candidate::Kind::DeclareType, nullptr, DSLType::Void };
		if (m_pendingWord.empty() || voidKeyword.label.compare(0, m_pendingWord.size(), m_pendingWord) == 0)
			m_candidates.push_back(oc::move(voidKeyword));
		break;
	}
	case ComposeMode::FunctionDeclareReturnType:
	case ComposeMode::ForVarType:
		m_candidates = AutoCompleteRules::typeKeywordCandidates(m_pendingWord);
		break;
	case ComposeMode::ForEachType:
	case ComposeMode::IfExistType:
	{
		// Element type first, as in `for`: the source stage then filters by it.
		m_candidates = AutoCompleteRules::typeKeywordCandidates(m_pendingWord);
		Candidate entityElement{ dslTypeName(DSLType::Entity), Candidate::Kind::DeclareType, nullptr, DSLType::Entity };
		if (m_pendingWord.empty() || entityElement.label.compare(0, m_pendingWord.size(), m_pendingWord) == 0)
			m_candidates.push_back(oc::move(entityElement));
		// "ref" binds the element by reference. Dropped once picked, so it cannot stack.
		if (!(m_composeMode == ComposeMode::ForEachType ? m_forEachRef : m_ifExistRef))
		{
			Candidate refKeyword{ "ref", Candidate::Kind::KeywordRef };
			if (m_pendingWord.empty() || refKeyword.label.compare(0, m_pendingWord.size(), m_pendingWord) == 0)
				m_candidates.push_back(oc::move(refKeyword));
		}
		// ifexist also binds components. Not gated on //@@require: no prior declaration is needed.
		if (m_composeMode == ComposeMode::IfExistType && !m_ifExistRef)
			for (const BindingObject& object : m_bindings.objects())
				if (dslIsComponentType(object.type))
				{
					const char* typeName = m_bindings.componentTypeName(object.type);
					if (typeName == nullptr)
						continue;
					Candidate c{ typeName, Candidate::Kind::DeclareType, nullptr, object.type };
					if (m_pendingWord.empty() || c.label.compare(0, m_pendingWord.size(), m_pendingWord) == 0)
						m_candidates.push_back(oc::move(c));
				}
		break;
	}
	case ComposeMode::ForEachSource:
		// Values that iterate as the element type, plus chainable values as dot-into waypoints (never confirmed bare).
		m_candidates = AutoCompleteRules::candidatesForAnyValue(atLine, m_document.file, m_document.sidebar, m_builtins, m_pendingWord);
		oc::erase_if(m_candidates, [&](const Candidate& c)
			{
				const DSLType type = candidateValueType(c);
				return !sequenceYields(type, m_forEachElementType) && !dslIsChainableType(type);
			});
		break;
	case ComposeMode::IfExistSource:
		// A component comes off an entity; other values come from a registered lookup. Chainable values are waypoints, as above.
		m_candidates = AutoCompleteRules::candidatesForAnyValue(atLine, m_document.file, m_document.sidebar, m_builtins, m_pendingWord);
		oc::erase_if(m_candidates, [&](const Candidate& c)
			{
				const DSLType type = candidateValueType(c);
				if (dslIsComponentType(m_ifExistType))
					return type != DSLType::Entity && !dslIsChainableType(type);
				const BindingObject* object = m_bindings.objectFor(type);
				const bool looksUp = object != nullptr && object->lookupEmit != nullptr
					&& object->lookupValueType == m_ifExistType
					// A `ref` binding additionally needs the container to allow element writes at all.
					&& !(m_ifExistRef && !object->elementWritable);
				return !looksUp && !dslIsChainableType(type);
			});
		break;
	case ComposeMode::IfExistKey:
	{
		// The key type comes from the container (Int for an array index).
		const BindingObject* container = ifExistContainer();
		m_candidates = AutoCompleteRules::candidatesFor(container != nullptr ? container->lookupKeyType : DSLType::Void,
			atLine, m_document.file, m_document.sidebar, m_builtins, m_pendingWord);
		break;
	}
	case ComposeMode::ForVarValue:
		m_candidates = AutoCompleteRules::candidatesFor(m_forVarType, atLine, m_document.file, m_document.sidebar, m_builtins, m_pendingWord);
		break;
	case ComposeMode::ForConditionOp:
		m_candidates = AutoCompleteRules::comparisonOperatorCandidates(m_pendingWord);
		break;
	case ComposeMode::ForConditionValue:
	{
		// The bound matches the condition's left side.
		DSLType boundType = chainElementType(m_forConditionLeftChain.terms);
		if (boundType == DSLType::Void)
			boundType = m_forVarType;
		m_candidates = AutoCompleteRules::candidatesFor(boundType, atLine, m_document.file, m_document.sidebar, m_builtins, m_pendingWord);
		injectLoopVarCandidate(boundType);
		break;
	}
	case ComposeMode::ForIncrementValue:
		// The step is constrained to the loop variable's type.
		m_candidates = AutoCompleteRules::candidatesFor(m_forVarType, atLine, m_document.file, m_document.sidebar, m_builtins, m_pendingWord);
		injectLoopVarCandidate(m_forVarType);
		break;
	case ComposeMode::ForIncrementOp:
		m_candidates = AutoCompleteRules::compoundAssignOperatorCandidates(m_pendingWord);
		break;
	case ComposeMode::ReassignValue:
		// Constrained to the target variable's type.
		m_candidates = AutoCompleteRules::candidatesFor(reassignTargetType(), atLine, m_document.file, m_document.sidebar, m_builtins, m_pendingWord, nullptr, /*offerComparisonLeads*/ true);
		break;
	case ComposeMode::ReassignOp:
		m_candidates = AutoCompleteRules::assignOperatorCandidates(m_pendingWord);
		break;
	case ComposeMode::ReturnValue:
		m_candidates = AutoCompleteRules::candidatesFor(AutoCompleteRules::enclosingFunctionReturnType(atLine, m_document.file),
			atLine, m_document.file, m_document.sidebar, m_builtins, m_pendingWord, nullptr, /*offerComparisonLeads*/ true);
		break;
	case ComposeMode::CallArgValue:
	{
		// An argument is a full chain compose: nested calls and waypoints are offered. A variadic tail (Void) takes any value, literals included.
		// excludeVariable: see callArgExcludeVariable.
		const DSLType paramType = currentCallParamType();
		m_candidates = (paramType == DSLType::Void)
			? AutoCompleteRules::candidatesForAnyValue(atLine, m_document.file, m_document.sidebar, m_builtins, m_pendingWord, callArgExcludeVariable(), /*offerLiterals*/ true)
			: AutoCompleteRules::candidatesFor(paramType, atLine, m_document.file, m_document.sidebar, m_builtins, m_pendingWord, callArgExcludeVariable());
		// A `ref` parameter takes a bare variable only: nested calls and waypoints are excluded.
		const CallStage& stage = m_callStack.back();
		const DSLSymbol::FunctionDeclaration& callee = oc::get<DSLSymbol::FunctionDeclaration>(stage.func->data);
		if (stage.argChains.size() < callee.parameterVarDeclarations.size()
			&& oc::get<DSLSymbol::VariableDeclaration>(callee.parameterVarDeclarations[stage.argChains.size()]->data).isRef)
			oc::erase_if(m_candidates, [](const Candidate& c) { return c.kind != Candidate::Kind::Variable; });
		break;
	}
	default:
		return; // free-typed identifiers: nothing to filter
	}

	// A closed string literal is a complete value: no other candidate may stay selectable, or Space would act on it.
	if (m_pendingWord.size() >= 2 && m_pendingWord.front() == '"' && m_pendingWord.back() == '"'
		&& m_pendingWord.find('"', 1) == m_pendingWord.size() - 1)
	{
		oc::erase_if(m_candidates, [](const Candidate& c) { return c.kind != Candidate::Kind::Literal; });
		m_candidateSelected = 0;
		return; // binding objects must not be appended below either
	}

	// Binding objects join the statement and value lists, not the operator or type pickers.
	switch (m_composeMode)
	{
	case ComposeMode::FilterCandidates:
	case ComposeMode::DeclareValue:
	case ComposeMode::ConditionLeft:
	case ComposeMode::ConditionRight:
	case ComposeMode::ForConditionLeft:
	case ComposeMode::ForVarValue:
	case ComposeMode::ForConditionValue:
	case ComposeMode::ForIncrementValue:
	case ComposeMode::ReassignValue:
	case ComposeMode::ReturnValue:
	case ComposeMode::ForEachSource:
	case ComposeMode::IfExistSource:
	case ComposeMode::IfExistKey:
		appendBindingObjects();
		break;
	case ComposeMode::CallArgValue:
	{
		// Same ref-parameter exclusion as above.
		const CallStage& stage = m_callStack.back();
		const DSLSymbol::FunctionDeclaration& callee = oc::get<DSLSymbol::FunctionDeclaration>(stage.func->data);
		if (stage.argChains.size() >= callee.parameterVarDeclarations.size()
			|| !oc::get<DSLSymbol::VariableDeclaration>(callee.parameterVarDeclarations[stage.argChains.size()]->data).isRef)
			appendBindingObjects();
		break;
	}
	default:
		break;
	}
	m_candidateSelected = 0;
}

void ScriptEditor::cancelCompose()
{
	m_composeMode = ComposeMode::None;
	m_composePrefix.clear();
	m_pendingWord.clear();
	m_candidates.clear();
	m_candidateSelected = 0;
	m_renameTarget = nullptr;
	m_redeclareTarget = nullptr;
	m_reassignEditExpr = nullptr;
	m_conditionChainHeader = nullptr;
	m_conditionOriginLine = nullptr;
	m_conditionValueReturnMode = ComposeMode::None;
	m_logicalTerms.clear();
	m_logicalOps.clear();
	m_exprStack.clear();
	m_exprHasPendingGroup = false;
	m_editChainExpr = nullptr;
	m_editAnchorSymbol = nullptr;
	m_replaceOpExpr = nullptr;
	m_callStack.clear();
	m_memberReceiver = nullptr;
	m_memberPath.clear();
	m_memberReceiverType = DSLType::Void;
	m_memberReturnMode = ComposeMode::None;
	m_memberExpectedType = DSLType::Void;
	m_memberAnyValue = false;
	m_reassignMemberPath.clear();
	m_flowEditLine = nullptr;
	m_flowEditLoopVar = nullptr;
	m_composeCoverStart = -1;
	m_composeCoverEnd = -1;
}

const Candidate* ScriptEditor::selectedCandidate() const
{
	if (m_candidates.empty())
		return nullptr;
	return &m_candidates[oc::clamp(m_candidateSelected, 0, static_cast<int>(m_candidates.size()) - 1)];
}

bool ScriptEditor::tryCompleteCandidateOnSpace()
{
	if (m_pendingWord.empty())
		return false; // needs a typed word
	const Candidate* picked = selectedCandidate();
	if (picked == nullptr || isParameterizedFunction(*picked))
		return false;
	const oc::string full = candidateDisplayText(*picked);
	if (full == m_pendingWord)
		return false;
	m_pendingWord = full;
	refreshCandidates();
	return true;
}

bool ScriptEditor::tryResolveCandidateOnSpace()
{
	if (tryCompleteCandidateOnSpace())
		return true;
	if (m_exprStack.size() != 1 || m_exprHasPendingGroup)
		return false;
	ExprFrame& top = m_exprStack[0];
	if (top.ops.size() != top.terms.size())
		return false;
	const Candidate* picked = selectedCandidate();
	if (picked == nullptr || isParameterizedFunction(*picked))
		return false; // parameterized: see tryBeginValueCallStaging
	// The term rests as the pending term: only an operator or a confirm continues from it.
	m_exprPendingGroup = PendingExprTerm{ false, *picked, {}, {} };
	m_exprHasPendingGroup = true;
	m_pendingWord.clear();
	m_candidates.clear();
	m_composePrefix = exprBasePrefix() + exprComposePrefixFromStack();
	return true;
}

void ScriptEditor::beginMemberReassign(const Candidate& member, oc::string pendingOperator)
{
	const oc::string lead = m_composePrefix + member.label + " ";
	m_reassignTarget = m_memberReceiver;
	m_reassignMemberPath = m_memberPath;
	m_reassignMemberPath.push_back(member.label);
	m_reassignOp = DSLOperator::Assign;
	m_reassignEditExpr = nullptr;
	m_memberReceiver = nullptr;
	m_memberReturnMode = ComposeMode::None;
	m_memberPath.clear();
	enterCompose(ComposeMode::ReassignOp, lead, oc::move(pendingOperator));
}

oc::string ScriptEditor::composeHint() const
{
	switch (m_composeMode)
	{
	case ComposeMode::None:
		return hasLineSelection()
			? "Alt+Up / Alt+Down or drag: move   Shift+Up / Shift+Down: select more   Del: delete   Ctrl+C / Ctrl+X: copy / cut   Esc: stop selecting"
			: "Type to edit.  Enter: new line   Del: delete   Alt+Up / Alt+Down: move   Shift+Up / Shift+Down: select   Ctrl+Z / Ctrl+Y: undo / redo   Ctrl+S: save";
	case ComposeMode::FilterCandidates:
		return "A statement: a keyword, a type to declare, a variable to assign, a function to call, # for a comment.";
	case ComposeMode::DeclareName: case ComposeMode::ForVarName: case ComposeMode::ForEachName: case ComposeMode::IfExistName:
		return "The new name. Space or = continues.";
	case ComposeMode::Rename:
		return "The new name. Enter renames every use, Esc keeps the old name.";
	case ComposeMode::DeclareValue: case ComposeMode::ReassignValue: case ComposeMode::EditExpr: case ComposeMode::ReturnValue:
		return "The value: operators and ( ) build an expression. Enter commits.";
	case ComposeMode::ConditionLeft: case ComposeMode::ForConditionLeft:
		return "The left side: then a comparator (< > = !). A bool value alone is a condition too, Enter commits it.";
	case ComposeMode::ConditionOp: case ComposeMode::ForConditionOp:
		return "A comparator: == != < > <= >=";
	case ComposeMode::ConditionRight:
		return "The right side. && or || adds a term, Enter commits.";
	case ComposeMode::FunctionDeclareName:
		return "The function's name. ( opens its parameters.";
	case ComposeMode::FunctionParamType: case ComposeMode::ForVarType: case ComposeMode::ForEachType: case ComposeMode::IfExistType:
		return "A type.";
	case ComposeMode::FunctionParamName:
		return "The parameter's name. , adds the next one, ) closes the list.";
	case ComposeMode::FunctionDeclareDone:
		return "Enter creates the function, - adds a return type.";
	case ComposeMode::FunctionReturnType: case ComposeMode::FunctionDeclareReturnType:
		return "The return type.";
	case ComposeMode::ForVarValue:
		return "The start value. , continues to the condition.";
	case ComposeMode::ForConditionValue:
		return "The bound. , continues to the increment.";
	case ComposeMode::ForIncrementOp: case ComposeMode::ReassignOp:
		return "An assignment: = += -= *= /= %=";
	case ComposeMode::ForIncrementValue:
		return "The step. Enter creates the loop.";
	case ComposeMode::ReplaceOperator:
		return "The new operator. Enter replaces it.";
	case ComposeMode::CallArgValue:
		return "This argument. , goes to the next one, ) closes the call.";
	case ComposeMode::CommentText:
		return "Comment text. Enter commits.";
	case ComposeMode::MemberSelect:
		return "A member or function of this object. . goes deeper.";
	case ComposeMode::ForEachSource: case ComposeMode::IfExistSource:
		return "What to read from. Enter commits.";
	case ComposeMode::IfExistKey:
		return "The index. Enter commits.";
	}
	return {};
}

void ScriptEditor::resetAfterDocumentReplaced()
{
	m_cursorLine = 0;
	m_cursorSpan = 0;
	m_pendingSelectTarget = nullptr;
	m_pendingSelectOperatorIndex = -1;
	m_pendingSelectGroupClose = false;
	m_pendingSelectLineEnd = -1;
	m_pendingComposeReturnValue = false;
	m_selectAnchor = -1;
	m_lineDrag = LineDrag::None;
	// The old lines point at freed symbols; a key may arrive before the next render.
	m_formatted = Syntax::format(m_document.file, m_compact);
}

bool ScriptEditor::isChainContinuationLine(int line) const
{
	const DSLCodeLine* source = m_formatted[line].sourceLine;
	const DSLSymbol* head = source != nullptr ? source->head() : nullptr;
	if (head == nullptr || head->type != ST::FlowControl)
		return false;
	const DSLFlowControl control = oc::get<DSLSymbol::FlowControl>(head->data).control;
	return control == DSLFlowControl::Else || control == DSLFlowControl::ElseIf;
}

int ScriptEditor::blockEndLine(int line) const
{
	const DSLCodeLine* source = m_formatted[line].sourceLine;
	if (source == nullptr || !Syntax::isBlockOpener(source->head()) || isChainContinuationLine(line))
		return line;
	const DSLSymbol* head = source->head();
	for (int i = line + 1; i < static_cast<int>(m_formatted.size()); ++i)
		if (m_formatted[i].sourceLine == nullptr && m_formatted[i].endOfSymbol == head)
			return i;
	return line;
}

int ScriptEditor::statementStartLine(int line) const
{
	if (m_formatted[line].sourceLine == nullptr)
	{
		for (int i = line - 1; i >= 0; --i)
			if (m_formatted[i].sourceLine != nullptr && m_formatted[i].sourceLine->head() == m_formatted[line].endOfSymbol)
				return i;
		return line;
	}
	if (isChainContinuationLine(line))
	{
		// The chain's head is the nearest non-continuation line at this level.
		for (int i = line - 1; i >= 0; --i)
			if (m_formatted[i].scopeLevel == m_formatted[line].scopeLevel && !isChainContinuationLine(i))
				return i;
	}
	return line;
}

void ScriptEditor::selectedLineRange(int& outFirst, int& outLast) const
{
	const int count = static_cast<int>(m_formatted.size());
	const int anchor = oc::clamp(hasLineSelection() ? m_selectAnchor : m_cursorLine, 0, count - 1);
	const int cursor = oc::clamp(m_cursorLine, 0, count - 1);
	int first = oc::min(anchor, cursor);
	int last = oc::max(anchor, cursor);
	int level = m_formatted[first].scopeLevel;
	for (int i = first; i <= last; ++i)
		level = oc::min(level, m_formatted[i].scopeLevel);
	while (first > 0 && m_formatted[first].scopeLevel > level)
		--first;
	first = statementStartLine(first);
	for (int i = first; i <= last; ++i)
	{
		const int end = blockEndLine(i);
		last = oc::max(last, end);
		i = end;
	}
	// Line 0 is the fixed blank line and is never selected with other lines.
	if (first == 0 && last > 0)
		first = 1;
	outFirst = first;
	outLast = last;
}

void ScriptEditor::extendLineSelection(int direction)
{
	if (!hasLineSelection())
	{
		m_selectAnchor = m_cursorLine;
		return;
	}
	const int count = static_cast<int>(m_formatted.size());
	int target = m_cursorLine;
	if (direction > 0)
		target = oc::min(blockEndLine(m_cursorLine) + 1, count - 1);
	else if (m_cursorLine > 1)
		target = statementStartLine(m_cursorLine - 1);
	m_cursorLine = target;
	m_cursorSpan = 0;
}

namespace
{
	using DocumentLines = oc::vector<oc::pair<int, oc::string>>;

	// Problems a move must not add: a function with a return type that does not end in a return (C4716).
	int countCompileProblems(const DocumentLines& lines, oc::string& outProblem)
	{
		int problems = 0;
		for (int i = 0; i < static_cast<int>(lines.size()); ++i)
		{
			const auto& [scope, text] = lines[i];
			if (scope == 0 && text.rfind("function ", 0) == 0 && text.find(" -> ") != oc::string::npos)
			{
				int end = i + 1;
				while (end < static_cast<int>(lines.size()) && lines[end].first > 0)
					++end;
				const bool endsInReturn = end - 1 > i && lines[end - 1].first == 1 && lines[end - 1].second.rfind("return", 0) == 0;
				if (!endsInReturn)
				{
					++problems;
					outProblem = "a function with a return type must end in a return";
				}
			}
		}
		return problems;
	}

	oc::string loaderReason(const oc::string& error)
	{
		const size_t reason = error.find("): ");
		return reason != oc::string::npos ? error.substr(reason + 3) : error;
	}
}

bool ScriptEditor::replaceDocumentLines(const DocumentLines& lines, const char* verb)
{
	DocumentLines current;
	for (const SyntaxLine& line : m_formatted)
		current.emplace_back(line.scopeLevel, line.text);
	oc::string problem, ignored;
	if (countCompileProblems(lines, problem) > countCompileProblems(current, ignored))
	{
		showError(oc::string(verb) + ": " + problem + ".");
		return false;
	}
	oc::string text = "//@@dsl 1\n" + ScriptLoader::directiveText(m_document);
	for (const auto& [scope, body] : lines)
	{
		text += "//@";
		for (int t = 0; t < scope; ++t)
			text += '\t';
		text += body;
		text += '\n';
	}
	text += "//@@end\n";
	const ScriptLoader::LoadResult result = ScriptLoader::loadFromText(m_document, text, "move", m_builtins, m_bindings);
	if (!result.success)
	{
		showError(oc::string(verb) + ": " + loaderReason(result.error));
		return false;
	}
	m_undoDirty = true;
	return true;
}

bool ScriptEditor::moveSelectedLines(int direction)
{
	int first = 0, last = 0;
	selectedLineRange(first, last);
	if (first == 0)
	{
		showError("The first line stays: it is where a new function goes.");
		return false;
	}
	const int count = static_cast<int>(m_formatted.size());
	const int level = m_formatted[first].scopeLevel;

	// Runs of the old lines in their new order: the moved block and its neighbour swap sides around the gap.
	int passFirst = 0, passLast = 0;
	int gapFirst = 0, gapLast = -1;
	int scopeDelta = 0;
	if (level == 0)
	{
		const auto isBlank = [&](int line) { return isBlankStatementLine(m_formatted[line]); };
		int neighbour = direction > 0 ? last + 1 : first - 1;
		while (neighbour > 0 && neighbour < count && isBlank(neighbour))
			neighbour += direction;
		if (neighbour >= count || neighbour <= 0)
		{
			setNotice(direction > 0 ? "Already the last one." : "Already the first one.");
			return false;
		}
		passFirst = direction > 0 ? neighbour : statementStartLine(neighbour);
		passLast = direction > 0 ? blockEndLine(neighbour) : neighbour;
		gapFirst = direction > 0 ? last + 1 : neighbour + 1;
		gapLast = direction > 0 ? neighbour - 1 : first - 1;
	}
	else
	{
		const int neighbour = direction > 0 ? last + 1 : first - 1;
		const SyntaxLine& line = m_formatted[neighbour];
		const bool isEnd = line.sourceLine == nullptr;
		const bool isContinuation = isChainContinuationLine(neighbour);
		const bool isOpener = !isEnd && !isContinuation && Syntax::isBlockOpener(line.sourceLine->head());
		if (level == 1 && ((direction > 0 && isEnd) || (direction < 0 && isOpener)))
		{
			showError("Statements stay inside their function.");
			return false;
		}
		if (direction > 0)
			scopeDelta = isEnd ? -1 : (isOpener ? +1 : 0);     // out past an `end`, or into the block below
		else
			scopeDelta = isEnd ? +1 : (isOpener ? -1 : 0);     // into the block above, or out over its header
		passFirst = passLast = neighbour;
	}

	DocumentLines lines;
	lines.reserve(m_formatted.size());
	const auto append = [&](int from, int to, int delta = 0)
	{
		for (int i = from; i <= to; ++i)
			lines.emplace_back(m_formatted[i].scopeLevel + delta, m_formatted[i].text);
	};
	if (direction > 0)
	{
		append(0, first - 1);
		append(passFirst, passLast);
		append(gapFirst, gapLast);
		append(first, last, scopeDelta);
		append(passLast + 1, count - 1);
	}
	else
	{
		append(0, passFirst - 1);
		append(first, last, scopeDelta);
		append(gapFirst, gapLast);
		append(passFirst, passLast);
		append(last + 1, count - 1);
	}

	const int passSize = passLast - passFirst + 1;
	const int gapSize = gapLast - gapFirst + 1;
	const int shift = direction > 0 ? passSize + gapSize : -(passSize + gapSize);
	const int cursorLine = m_cursorLine + shift;
	const int cursorSpan = m_cursorSpan;
	const int anchor = hasLineSelection() ? m_selectAnchor + shift : -1;
	if (!replaceDocumentLines(lines, "Not moved"))
		return false;
	resetAfterDocumentReplaced();
	m_cursorLine = oc::clamp(cursorLine, 0, static_cast<int>(m_formatted.size()) - 1);
	m_cursorSpan = cursorSpan;
	m_selectAnchor = anchor;
	clampCursor();
	return true;
}

void ScriptEditor::deleteSelectedLines()
{
	int first = 0, last = 0;
	selectedLineRange(first, last);
	if (first == 0)
		return;
	DocumentLines lines;
	for (int i = 0; i < static_cast<int>(m_formatted.size()); ++i)
		if (i < first || i > last)
			lines.emplace_back(m_formatted[i].scopeLevel, m_formatted[i].text);
	if (!replaceDocumentLines(lines, "Not deleted"))
		return;
	resetAfterDocumentReplaced();
	m_pendingSelectLineEnd = first - 1;
	m_cursorLine = oc::clamp(first - 1, 0, static_cast<int>(m_formatted.size()) - 1);
}

void ScriptEditor::trackUndo()
{
	// Only a press or a release can change the document: compare text only then.
	const ImGuiIO& io = ImGui::GetIO();
	if (ImGui::IsAnyItemActive() || io.MouseReleased[0])
		m_undoDirty = true;
	if (!m_undoDirty || m_composeMode != ComposeMode::None)
		return;
	m_undoDirty = false;
	oc::string text = documentText();
	if (m_undoCurrentText.empty())
	{
		m_savedText = text; // the first look after a load is the state on disk
		m_undoCurrentText = oc::move(text);
	}
	else if (text != m_undoCurrentText)
	{
		// Safety net: a document the loader refuses never stands, or Save would write a file that cannot be opened.
		oc::string error;
		if (!documentLoads(error))
		{
			const int line = m_undoCursorLine, span = m_undoCursorSpan;
			ScriptLoader::loadFromText(m_document, m_undoCurrentText, "undo", m_builtins, m_bindings);
			resetAfterDocumentReplaced();
			m_cursorLine = line;
			m_cursorSpan = span;
			showError("Not applied: " + loaderReason(error));
			return;
		}
		static constexpr size_t c_maxSteps = 500;
		if (m_undoStack.size() >= c_maxSteps)
			m_undoStack.erase(m_undoStack.begin());
		m_undoStack.push_back(UndoEntry{ oc::move(m_undoCurrentText), m_undoCursorLine, m_undoCursorSpan });
		m_redoStack.clear();
		m_undoCurrentText = oc::move(text);
	}
	m_undoCursorLine = m_cursorLine;
	m_undoCursorSpan = m_cursorSpan;
}

void ScriptEditor::stepUndo(bool redo)
{
	cancelCompose();
	oc::vector<UndoEntry>& from = redo ? m_redoStack : m_undoStack;
	oc::vector<UndoEntry>& to = redo ? m_undoStack : m_redoStack;
	if (from.empty())
	{
		setNotice(redo ? "Nothing to redo." : "Nothing to undo.");
		return;
	}
	UndoEntry entry = oc::move(from.back());
	from.pop_back();
	const ScriptLoader::LoadResult result = ScriptLoader::loadFromText(m_document, entry.text, "undo", m_builtins, m_bindings);
	if (!result.success)
	{
		showError("Undo failed: " + result.error);
		return;
	}
	to.push_back(UndoEntry{ oc::move(m_undoCurrentText), m_cursorLine, m_cursorSpan });
	m_undoCurrentText = oc::move(entry.text);
	resetAfterDocumentReplaced();
	m_cursorLine = entry.cursorLine;
	m_cursorSpan = entry.cursorSpan;
	m_undoCursorLine = entry.cursorLine;
	m_undoCursorSpan = entry.cursorSpan;
}

void ScriptEditor::deleteCurrentStatement()
{
	if (m_cursorLine < 0 || m_cursorLine >= static_cast<int>(m_formatted.size()))
		return;
	const SyntaxLine& line = m_formatted[m_cursorLine];
	if (line.sourceLine == nullptr)
	{
		showError("An end goes with its block: select the block's first word.");
		return;
	}
	// Backspace on the head's span deletes the statement (keyword, call name, operator, declaration type).
	const DSLSymbol* head = line.sourceLine->head();
	int headSpan = -1;
	for (int s = 0; s < static_cast<int>(line.spans.size()) && headSpan < 0; ++s)
	{
		const SyntaxSpan& span = line.spans[s];
		const bool isDeclarationType = span.symbol != nullptr && span.symbol->type == ST::TypeDeclaration && head != nullptr
			&& head->type == ST::VariableDeclaration && oc::get<DSLSymbol::VariableDeclaration>(head->data).typeSymbol == span.symbol;
		if (isDeclarationType || (span.symbol == head && span.slot.kind == SlotRef::Kind::LineHead))
			headSpan = s;
	}
	if (headSpan < 0)
		return;
	const int previousSpan = m_cursorSpan;
	m_cursorSpan = headSpan;
	SDL_Event backspace{};
	backspace.type = SDL_EVENT_KEY_DOWN;
	backspace.key.scancode = SDL_SCANCODE_BACKSPACE;
	handleKeyEvent(backspace);
	if (m_composeMode != ComposeMode::None)
	{
		cancelCompose();
		m_cursorSpan = previousSpan;
	}
}

// Clears the previous stage's candidates first: free-typing modes do not refresh them.
void ScriptEditor::enterCompose(ComposeMode mode, oc::string prefix, oc::string pendingWord)
{
	m_composeMode = mode;
	m_composePrefix = oc::move(prefix);
	m_pendingWord = oc::move(pendingWord);
	m_candidates.clear();
	m_candidateSelected = 0;
	refreshCandidates();
}

bool ScriptEditor::hasCandidateList() const
{
	switch (m_composeMode)
	{
	case ComposeMode::FilterCandidates:
	case ComposeMode::ConditionLeft:
	case ComposeMode::ConditionOp:
	case ComposeMode::ConditionRight:
	case ComposeMode::FunctionParamType:
	case ComposeMode::FunctionReturnType:
	case ComposeMode::FunctionDeclareReturnType:
	case ComposeMode::ForVarType:
	case ComposeMode::ForEachType:
	case ComposeMode::ForEachSource:
	case ComposeMode::IfExistType:
	case ComposeMode::IfExistSource:
	case ComposeMode::IfExistKey:
	case ComposeMode::ForConditionLeft:
	case ComposeMode::ForConditionOp:
	case ComposeMode::ForConditionValue:
	case ComposeMode::ForIncrementOp:
	case ComposeMode::ForIncrementValue:
	case ComposeMode::ReplaceOperator:
	case ComposeMode::ReturnValue:
	case ComposeMode::ReassignOp:
	case ComposeMode::MemberSelect:
	case ComposeMode::EditExpr:
	case ComposeMode::CallArgValue:
	case ComposeMode::DeclareValue:
	case ComposeMode::ForVarValue:
	case ComposeMode::ReassignValue:
		return true;
	default:
		return false;
	}
}

void ScriptEditor::confirmCompose(bool allowCommit)
{
	if (m_composeMode == ComposeMode::None)
		return;

	// A statement word that matches nothing stays in the box: a confirm has nothing to apply.
	if (m_composeMode == ComposeMode::FilterCandidates && !m_pendingWord.empty() && m_candidates.empty())
		return;

	// A parameterized Function candidate stages its arguments first: there is no bare form to confirm.
	// requireTypedText is false: Space or Enter is the deliberate "use the highlighted entry" gesture.
	if (isChainComposeMode() && tryBeginValueCallStaging(/*requireTypedText*/ false))
		return;

	// A binding object dots into its members on confirm; it has no bare form.
	if (m_composeMode != ComposeMode::MemberSelect)
	{
		const Candidate* picked = selectedCandidate();
		if (hasCandidateList() && picked != nullptr && picked->kind == Candidate::Kind::BindingObject)
		{
			enterMemberSelect(picked->refSymbol);
			return;
		}
	}

	if (m_composeMode == ComposeMode::MemberSelect)
	{
		const Candidate* picked = selectedCandidate();
		if (picked == nullptr)
			return;
		const ComposeMode back = m_memberReturnMode;
		const bool statementContext = back == ComposeMode::FilterCandidates;

		// A partly typed segment completes to its bare label and stays in MemberSelect ("self.par" -> "self.parent").
		// The next confirm resolves it. Nothing left to complete: the confirm resolves the pick below.
		if (!m_pendingWord.empty() && m_pendingWord != picked->label)
		{
			m_pendingWord = picked->label;
			refreshCandidates();
			return;
		}

		if (isParameterizedFunction(*picked))
		{
			// Stage the dot-call's arguments. The suspended chain is saved into the new CallStage, as in tryBeginValueCallStaging.
			const oc::string outerLead = statementContext ? oc::string() : (chainLeadTextFor(back) + exprComposePrefixFromStack());
			CallStage& stage = m_callStack.emplace_back();
			stage.func = picked->refSymbol;
			stage.receiver = picked->receiver;
			stage.receiverPath = joinedMemberPath(m_memberPath);
			stage.returnMode = statementContext ? ComposeMode::None : back;
			stage.outerLeadText = outerLead;
			stage.savedExprStack = oc::move(m_exprStack);
			stage.savedPendingGroup = oc::move(m_exprPendingGroup);
			stage.savedHasPendingGroup = m_exprHasPendingGroup;
			m_memberReceiver = nullptr;
			m_memberReturnMode = ComposeMode::None;
			m_memberPath.clear();
			m_exprStack.assign(1, ExprFrame{});
			m_exprHasPendingGroup = false;
			enterCompose(ComposeMode::CallArgValue, callStagePrefix());
			return;
		}
		if (picked->kind != Candidate::Kind::Function && picked->kind != Candidate::Kind::Member)
			return;

		// A function keeps the path it is called through (receiverPath); a member's path rides in its label.
		Candidate chosen = *picked;
		if (chosen.kind == Candidate::Kind::Function)
			chosen.receiverPath = joinedMemberPath(m_memberPath);
		else if (!m_memberPath.empty())
			chosen.label = joinedMemberPath(m_memberPath) + "." + chosen.label;

		if (statementContext)
		{
			if (chosen.kind == Candidate::Kind::Member)
			{
				// A non-writable member (self.physics) has no statement form: it must keep dotting toward a call.
				if (!picked->memberWritable)
					return;
				// A writable member as an assignment TARGET: stage `root.path op value` through the Reassign flow.
				beginMemberReassign(*picked, {});
				return;
			}
			// A zero-argument dot-call statement commits its line: Enter only.
			if (!allowCommit)
				return;
			DSLCodeLine* linePtr = currentLineHeadOrCancel();
			if (linePtr == nullptr)
				return;
			DSLCodeLine& line = *linePtr;
			cancelCompose();
			line.symbols.clear();
			m_pendingSelectTarget = buildValueFromCandidate(chosen, line);
			return;
		}

		// Value context: a chainable member that does not match the slot type is only a waypoint, never the value.
		if (chosen.kind == Candidate::Kind::Member && !m_memberAnyValue && m_memberExpectedType != DSLType::Void
			&& chosen.declareType != m_memberExpectedType)
			return;

		// The resolved member becomes a pending term of the suspended chain (commitCallStatement's value branch).
		PendingExprTerm term;
		term.candidate = oc::move(chosen);
		m_memberReceiver = nullptr;
		m_memberReturnMode = ComposeMode::None;
		m_memberPath.clear();
		enterCompose(back, "");
		m_exprPendingGroup = oc::move(term);
		m_exprHasPendingGroup = true;
		m_candidates.clear(); // operators continue the resolved term
		m_composePrefix = exprBasePrefix() + exprComposePrefixFromStack();
		// The resolved term is this stage's operand, so the same keystroke advances the resumed stage.
		// Re-entry is safe: the list is cleared, so the call resolves the pending term instead of looping into MemberSelect.
		confirmCompose(allowCommit);
		return;
	}

	if (m_composeMode == ComposeMode::CommentText)
	{
		if (!allowCommit)
			return; // Enter only: Space is content
		DSLCodeLine* linePtr = currentLineHeadOrCancel();
		if (linePtr == nullptr)
			return;
		DSLCodeLine& line = *linePtr;
		const oc::string text = m_pendingWord;
		cancelCompose();
		line.symbols.clear();
		m_pendingSelectTarget = pushSymbol(line, ST::Comment, DSLSymbol::Comment{ text });
		return;
	}

	if (m_composeMode == ComposeMode::Rename)
	{
		if (!allowCommit)
			return; // Enter only
		if (m_pendingWord.empty() || m_renameTarget == nullptr)
		{
			cancelCompose();
			return;
		}
		if (m_renameTarget->type == ST::FunctionDeclaration)
		{
			// An entry-point name is reserved for the EXPORTS checkbox (toggleEntryFunction): a rename cannot make an unlocked one.
			if (AutoCompleteRules::isFunctionNameTaken(m_pendingWord, m_document.file, m_builtins, m_renameTarget)
				|| isEntryPointName(m_pendingWord))
				return; // name already taken
			oc::get<DSLSymbol::FunctionDeclaration>(m_renameTarget->data).name = m_pendingWord;
			m_pendingSelectTarget = m_renameTarget;
			cancelCompose();
			return;
		}
		if (m_renameTarget->line != nullptr
			&& AutoCompleteRules::isNameInScope(m_pendingWord, *m_renameTarget->line, m_document.file, m_document.sidebar, m_builtins, m_renameTarget))
			return; // name already taken in this scope
		oc::get<DSLSymbol::VariableDeclaration>(m_renameTarget->data).name = m_pendingWord;
		m_pendingSelectTarget = m_renameTarget;
		cancelCompose();
		return;
	}

	if (m_composeMode == ComposeMode::DeclareName)
	{
		if (m_pendingWord.empty())
			return; // need a name before moving on
		const SyntaxSpan* span = currentSpan(m_formatted, m_cursorLine, m_cursorSpan);
		if (span == nullptr || span->slot.line == nullptr)
		{
			cancelCompose();
			return;
		}
		// A re-declare's own name is not a collision (m_redeclareTarget is null for a new declaration).
		if (AutoCompleteRules::isNameInScope(m_pendingWord, *span->slot.line, m_document.file, m_document.sidebar, m_builtins, m_redeclareTarget))
			return; // name already taken in this scope
		m_pendingDeclareName = m_pendingWord;
		enterChainStage(ComposeMode::DeclareValue);
		return;
	}

	if (m_composeMode == ComposeMode::DeclareValue)
	{
		if (!allowCommit)
		{
			tryResolveCandidateOnSpace(); // Enter only: Space resolves the term into the chain
			return;
		}
		// No placeholders: an incomplete value refuses to confirm. Escape abandons.

		// Re-authoring an existing declaration commits in place, never through the whole-line rebuild below.
		if (m_redeclareTarget != nullptr)
		{
			oc::vector<PendingExprTerm> terms;
			oc::vector<DSLOperator> ops;
			if (!exprTryFinalize(terms, ops) || terms.empty())
				return;
			if (m_pendingDeclareType == DSLType::Bool && containsNonBoolTerm(terms))
				return; // a numeric lead is not a bool value: type a comparator
			commitRedeclare(terms, ops);
			return;
		}

		oc::vector<PendingExprTerm> terms;
		oc::vector<DSLOperator> ops;
		if (!exprTryFinalize(terms, ops) || terms.empty())
			return; // keep composing until valid
		if (m_pendingDeclareType == DSLType::Bool && containsNonBoolTerm(terms))
			return; // a numeric lead is not a bool value: type a comparator

		DSLCodeLine* linePtr = currentLineHeadOrCancel();
		if (linePtr == nullptr)
			return;
		DSLCodeLine& line = *linePtr;
		const oc::string name = m_pendingDeclareName;
		const DSLType type = m_pendingDeclareType;
		cancelCompose();
		applyDeclareVariable(name, type, terms, ops, line);
		return;
	}

	if (m_composeMode == ComposeMode::ReassignOp)
	{
		const Candidate* picked = selectedCandidate();
		if (picked == nullptr || m_reassignTarget == nullptr)
			return;
		m_reassignOp = picked->op;
		enterChainStage(ComposeMode::ReassignValue);
		return;
	}

	if (m_composeMode == ComposeMode::ReassignValue)
	{
		if (!allowCommit)
		{
			tryResolveCandidateOnSpace();
			return; // Enter only
		}
		// No placeholders, as in DeclareValue.
		oc::vector<PendingExprTerm> terms;
		oc::vector<DSLOperator> ops;
		if (!exprTryFinalize(terms, ops) || terms.empty())
			return;
		if (reassignTargetType() == DSLType::Bool && containsNonBoolTerm(terms))
			return; // a numeric lead is not a bool value: type a comparator
		if (m_reassignEditExpr != nullptr)
			commitReassignInPlace(terms, ops);
		else
			commitReassignStatement(terms, ops);
		return;
	}

	if (m_composeMode == ComposeMode::EditExpr)
	{
		if (!allowCommit)
		{
			tryResolveCandidateOnSpace();
			return; // Enter only
		}
		oc::vector<PendingExprTerm> terms;
		oc::vector<DSLOperator> ops;
		if (!exprTryFinalize(terms, ops))
			return; // keep composing
		if (terms.empty())
		{
			cancelCompose(); // the occupant stays as it was
			return;
		}
		if (m_editValueType == DSLType::Bool && containsNonBoolTerm(terms))
			return; // a numeric lead is not a bool value: type a comparator
		applyEditExpr(terms, ops);
		return;
	}

	if (m_composeMode == ComposeMode::ReturnValue)
	{
		if (!allowCommit)
		{
			tryResolveCandidateOnSpace();
			return; // Enter only
		}
		// A `return` commits its whole value in one step: there is no intermediate state.
		oc::vector<PendingExprTerm> terms;
		oc::vector<DSLOperator> ops;
		if (!exprTryFinalize(terms, ops) || terms.empty())
			return; // keep composing until valid
		// A re-edit resolves its own line; a fresh statement uses the cursor's slot.
		DSLCodeLine* linePtr = (m_flowEditLine != nullptr) ? m_flowEditLine : currentLineHeadOrCancel();
		if (linePtr == nullptr)
			return;
		DSLCodeLine& line = *linePtr;
		if (AutoCompleteRules::enclosingFunctionReturnType(line, m_document.file) == DSLType::Bool && containsNonBoolTerm(terms))
			return; // a numeric lead is not a bool value: type a comparator
		cancelCompose();
		line.symbols.clear();
		DSLSymbol* value = buildExpressionFromTerms(terms, ops, line);
		pushSymbol(line, ST::FlowControl, DSLSymbol::FlowControl{ DSLFlowControl::Return, value });
		selectExpressionTail(value);
		return;
	}

	if (m_composeMode == ComposeMode::CallArgValue)
	{
		// One argument resolves per confirm. The call commits once every parameter has a value, on Enter or ')'.
		CallStage& stage = m_callStack.back();
		const DSLSymbol::FunctionDeclaration& callee = oc::get<DSLSymbol::FunctionDeclaration>(stage.func->data);
		const size_t declaredCount = callee.parameterVarDeclarations.size();
		// Past the declared parameters: a variadic tail, closed only by ')' or Enter.
		const bool inVarargs = callee.isVariadic && stage.argChains.size() >= declaredCount;

		// Space stops short of a fixed-arity call's last argument, or the argument seals at its first term.
		// A variadic callee has no known last argument, so the guard does not apply.
		if (!allowCommit && !callee.isVariadic && stage.argChains.size() + 1 == declaredCount)
		{
			tryResolveCandidateOnSpace();
			return; // completing the call is an Enter or ')' gesture
		}

		oc::vector<PendingExprTerm> terms;
		oc::vector<DSLOperator> ops;
		if (!exprTryFinalize(terms, ops) || terms.empty())
		{
			// An empty slot closes a variadic list: zero varargs, or ')' after the last one.
			if (allowCommit && inVarargs)
				commitCallStatement();
			return; // otherwise keep composing
		}
		if (!inVarargs)
		{
			const DSLSymbol::VariableDeclaration& param = oc::get<DSLSymbol::VariableDeclaration>(
				callee.parameterVarDeclarations[stage.argChains.size()]->data);
			const DSLType paramType = oc::get<DSLSymbol::TypeDeclaration>(param.typeSymbol->data).type;
			if (param.isRef && (terms.size() != 1 || !ops.empty() || terms[0].isGroup || !terms[0].callArgs.empty()
				|| terms[0].candidate.kind != Candidate::Kind::Variable))
				return; // a `ref` parameter takes a bare variable only:
				         // no compound expression or nested call
			if (paramType == DSLType::Bool && containsNonBoolTerm(terms))
				return; // a numeric lead is not a bool value: type a comparator
		}

		stage.argChains.push_back(PendingExprChain{ oc::move(terms), oc::move(ops) });
		// A variadic list closes on ')' or Enter, which may be the keystroke that resolved the argument.
		if (callee.isVariadic ? (allowCommit && stage.argChains.size() >= declaredCount)
			: stage.argChains.size() == declaredCount)
			commitCallStatement();
		else
		{
			m_exprStack.assign(1, ExprFrame{});
			m_exprHasPendingGroup = false;
			enterCompose(ComposeMode::CallArgValue, callStagePrefix());
		}
		return;
	}

	if (m_composeMode == ComposeMode::ReplaceOperator)
	{
		if (!allowCommit)
		{
			tryCompleteCandidateOnSpace();
			return; // Enter only
		}
		const Candidate* picked = selectedCandidate();
		if (picked == nullptr)
			return;
		DSLSymbol* expr = m_replaceOpExpr;
		const int index = m_replaceOpIndex;
		const DSLOperator op = picked->op;
		cancelCompose();
		// Flat chain storage makes a swap a one-field write: precedence lives in the transpiler.
		oc::get<DSLSymbol::Expression>(expr->data).operators[index] = op;
		m_pendingSelectTarget = expr;
		m_pendingSelectOperatorIndex = index;
		return;
	}

	if (m_composeMode == ComposeMode::FunctionDeclareName)
	{
		if (m_pendingWord.empty())
			return; // need a name before moving on
		// An entry-point name is reserved for toggleEntryFunction.
		if (isEntryPointName(m_pendingWord))
			return;
		// A re-authored function's own name is not a collision.
		if (AutoCompleteRules::isFunctionNameTaken(m_pendingWord, m_document.file, m_builtins,
			m_flowEditLine != nullptr ? m_flowEditLine->head() : nullptr))
			return; // name already taken
		m_pendingFunctionName = m_pendingWord;
		m_pendingParamTypes.clear();
		m_pendingParamNames.clear();
		m_pendingParamRefs.clear();
		m_pendingParamRef = false; // "ref" is picked per parameter
		enterCompose(ComposeMode::FunctionParamType, paramTypeStagePrefix());
		return;
	}

	if (m_composeMode == ComposeMode::FunctionParamType)
	{
		// Confirm picks the highlighted entry, then names the parameter.
		const Candidate* picked = selectedCandidate();
		if (picked == nullptr)
			return;
		if (picked->kind == Candidate::Kind::KeywordRef)
		{
			// A modifier, not a pick: flags the parameter and returns for its type.
			m_pendingParamRef = true;
			enterCompose(ComposeMode::FunctionParamType, paramTypeStagePrefix());
			return;
		}
		m_pendingParamType = picked->declareType;
		enterCompose(ComposeMode::FunctionParamName, currentParamPrefix());
		return;
	}

	if (m_composeMode == ComposeMode::FunctionParamName)
	{
		// Space or Enter ends the parameter list, as ')' does. A duplicate name refuses instead of dropping the parameter.
		if (!m_pendingWord.empty())
		{
			if (isPendingParamNameTaken(m_pendingWord))
				return;
			m_pendingParamTypes.push_back(m_pendingParamType);
			m_pendingParamNames.push_back(m_pendingWord);
			m_pendingParamRefs.push_back(m_pendingParamRef);
		}
		enterCompose(ComposeMode::FunctionDeclareDone, functionDeclarePrefix() + ")");
		return;
	}

	if (m_composeMode == ComposeMode::FunctionDeclareDone)
	{
		// Enter commits the function as staged. '-' would open the return-type pick instead.
		if (!allowCommit)
			return;
		commitFunctionDeclaration();
		return;
	}

	if (m_composeMode == ComposeMode::FunctionDeclareReturnType)
	{
		if (!allowCommit)
		{
			tryCompleteCandidateOnSpace();
			return; // Enter only
		}
		const Candidate* picked = selectedCandidate();
		if (picked == nullptr)
			return;
		m_pendingReturnType = picked->declareType;
		commitFunctionDeclaration();
		return;
	}

	if (m_composeMode == ComposeMode::FunctionReturnType)
	{
		if (!allowCommit)
		{
			tryCompleteCandidateOnSpace();
			return; // Enter only
		}
		const Candidate* picked = selectedCandidate();
		if (picked == nullptr)
			return;
		const SyntaxSpan* span = currentSpan(m_formatted, m_cursorLine, m_cursorSpan);
		if (span == nullptr || span->slot.kind != SlotRef::Kind::FunctionReturnType || span->slot.parent == nullptr)
		{
			cancelCompose();
			return;
		}
		DSLSymbol* funcSymbol = span->slot.parent;
		DSLSymbol::FunctionDeclaration& f = oc::get<DSLSymbol::FunctionDeclaration>(funcSymbol->data);
		const DSLType oldReturnType = f.returnType;
		f.returnType = picked->declareType;
		m_pendingSelectTarget = funcSymbol;
		cancelCompose();
		if (f.returnType != oldReturnType)
			applyFunctionReturnChange(funcSymbol, f.returnType); // old returns out, fresh `return |` seeded
		return;
	}

	if (m_composeMode == ComposeMode::ForEachType)
	{
		const Candidate* picked = selectedCandidate();
		if (picked == nullptr)
			return;
		if (picked->kind == Candidate::Kind::KeywordRef)
		{
			// A modifier, not a pick: returns for the element type.
			m_forEachRef = true;
			enterCompose(ComposeMode::ForEachType, forEachTypeStagePrefix());
			return;
		}
		// Entity elements are already handles: `ref` would be a no-op, so the combination is refused.
		if (m_forEachRef && dslIsEngineObjectType(picked->declareType))
			return;
		m_forEachElementType = picked->declareType;
		enterCompose(ComposeMode::ForEachName, forEachTypeStagePrefix() + dslTypeName(m_forEachElementType) + " ");
		return;
	}

	if (m_composeMode == ComposeMode::IfExistType)
	{
		const Candidate* picked = selectedCandidate();
		if (picked == nullptr)
			return;
		if (picked->kind == Candidate::Kind::KeywordRef)
		{
			m_ifExistRef = true;
			enterCompose(ComposeMode::IfExistType, ifExistTypeStagePrefix());
			return;
		}
		if (m_ifExistRef && dslIsEngineObjectType(picked->declareType))
			return; // same handle rule as foreach above
		m_ifExistType = picked->declareType;
		enterCompose(ComposeMode::IfExistName, ifExistTypeStagePrefix() + dslTypeName(m_ifExistType) + " ");
		return;
	}

	if (m_composeMode == ComposeMode::IfExistName)
	{
		if (m_pendingWord.empty())
			return; // need a name before moving on
		const SyntaxSpan* span = currentSpan(m_formatted, m_cursorLine, m_cursorSpan);
		if (span == nullptr || span->slot.line == nullptr)
		{
			cancelCompose();
			return;
		}
		// m_flowEditLoopVar is null when authoring fresh.
		if (AutoCompleteRules::isNameInScope(m_pendingWord, *span->slot.line, m_document.file, m_document.sidebar, m_builtins, m_flowEditLoopVar))
			return; // name already taken in this scope
		m_ifExistName = m_pendingWord;
		m_ifExistContainerChain = PendingExprChain{};
		enterChainStage(ComposeMode::IfExistSource);
		return;
	}

	if (m_composeMode == ComposeMode::IfExistSource)
	{
		// The key follows the container, so Space advances once the container resolves: one keystroke, one action.
		if (!allowCommit && tryResolveCandidateOnSpace())
			return;
		PendingExprChain container;
		if (!captureComposedChain(container))
			return; // keep composing
		// A component source is an Entity with no key: it commits here.
		if (dslIsComponentType(m_ifExistType))
		{
			if (chainElementType(container.terms) != DSLType::Entity)
				return;
			m_ifExistContainerChain = container;
			if (allowCommit)
				commitIfExistStatement(PendingExprChain{});
			return;
		}
		const BindingObject* object = m_bindings.objectFor(chainElementType(container.terms));
		if (object == nullptr || object->lookupEmit == nullptr || object->lookupValueType != m_ifExistType)
			return;
		if (m_ifExistRef && !object->elementWritable)
			return; // read-only container elements
		m_ifExistContainerChain = container;
		// Without a key this is the last stage: committing stays Enter-only.
		if (object->lookupKeyType == DSLType::Void)
		{
			if (allowCommit)
				commitIfExistStatement(PendingExprChain{});
			return;
		}
		enterChainStage(ComposeMode::IfExistKey);
		return;
	}

	if (m_composeMode == ComposeMode::IfExistKey)
	{
		if (!allowCommit)
		{
			tryResolveCandidateOnSpace();
			return; // the key is the last stage: Enter only
		}
		PendingExprChain key;
		if (!captureComposedChain(key))
			return;
		const BindingObject* container = ifExistContainer();
		if (container == nullptr || chainElementType(key.terms) != container->lookupKeyType)
			return;
		commitIfExistStatement(key);
		return;
	}

	if (m_composeMode == ComposeMode::ForEachName)
	{
		if (m_pendingWord.empty())
			return; // need a name before moving on
		const SyntaxSpan* span = currentSpan(m_formatted, m_cursorLine, m_cursorSpan);
		if (span == nullptr || span->slot.line == nullptr)
		{
			cancelCompose();
			return;
		}
		// A re-edited header's own name is not a collision (m_flowEditLoopVar is null for a fresh one).
		if (AutoCompleteRules::isNameInScope(m_pendingWord, *span->slot.line, m_document.file, m_document.sidebar, m_builtins, m_flowEditLoopVar))
			return; // name already taken in this scope
		m_forEachElementName = m_pendingWord;
		enterChainStage(ComposeMode::ForEachSource);
		return;
	}

	if (m_composeMode == ComposeMode::ForEachSource)
	{
		if (!allowCommit)
		{
			tryResolveCandidateOnSpace();
			return; // Enter only
		}
		PendingExprChain sequence;
		if (!captureComposedChain(sequence))
			return; // keep composing
		// Catches typed edge cases; the candidate list is the primary filter.
		if (!sequenceYields(chainElementType(sequence.terms), m_forEachElementType))
			return;
		commitForEachStatement(sequence);
		return;
	}

	if (m_composeMode == ComposeMode::ForVarType)
	{
		const Candidate* picked = selectedCandidate();
		if (picked == nullptr)
			return;
		m_forVarType = picked->declareType;
		enterCompose(ComposeMode::ForVarName, "for " + oc::string(dslTypeName(m_forVarType)) + " ");
		return;
	}

	if (m_composeMode == ComposeMode::ForVarName)
	{
		if (m_pendingWord.empty())
			return; // need a name before moving on
		const SyntaxSpan* span = currentSpan(m_formatted, m_cursorLine, m_cursorSpan);
		if (span == nullptr || span->slot.line == nullptr)
		{
			cancelCompose();
			return;
		}
		// A re-edited loop's own name is not a collision (m_flowEditLoopVar is null for a fresh loop).
		if (AutoCompleteRules::isNameInScope(m_pendingWord, *span->slot.line, m_document.file, m_document.sidebar, m_builtins, m_flowEditLoopVar))
			return; // name already taken in this scope
		m_forVarName = m_pendingWord;
		m_forVarInitChain = PendingExprChain{};
		enterChainStage(ComposeMode::ForVarValue);
		return;
	}

	if (m_composeMode == ComposeMode::ForVarValue)
	{
		PendingExprChain init;
		if (!captureComposedChain(init))
			return;
		m_forVarInitChain = init;
		// The condition is seeded with the loop variable as its left side.
		const PendingExprChain seed = loopVarSeedChain();
		enterChainStage(ComposeMode::ForConditionLeft, &seed);
		m_forSeedFresh = true;
		return;
	}

	if (m_composeMode == ComposeMode::ForConditionLeft)
	{
		PendingExprChain left;
		if (!captureComposedChain(left))
			return;
		m_forConditionLeftChain = left;
		enterCompose(ComposeMode::ForConditionOp, forVarDeclPrefix() + ", " + chainDisplayText(left) + " ");
		return;
	}

	if (m_composeMode == ComposeMode::ForConditionOp)
	{
		const Candidate* picked = selectedCandidate();
		if (picked == nullptr)
			return;
		m_forConditionOpCandidate = *picked;
		enterChainStage(ComposeMode::ForConditionValue);
		return;
	}

	if (m_composeMode == ComposeMode::ForConditionValue)
	{
		PendingExprChain bound;
		if (!captureComposedChain(bound))
			return;
		m_forConditionValueChain = bound;
		enterCompose(ComposeMode::ForIncrementOp, forConditionPrefix() + ", " + m_forVarName + " ");
		return;
	}

	if (m_composeMode == ComposeMode::ForIncrementOp)
	{
		const Candidate* picked = selectedCandidate();
		if (picked == nullptr)
			return;
		m_forIncrementOpCandidate = *picked;
		enterChainStage(ComposeMode::ForIncrementValue);
		return;
	}

	if (m_composeMode == ComposeMode::ForIncrementValue)
	{
		if (!allowCommit)
		{
			tryResolveCandidateOnSpace();
			return; // Enter only
		}
		// Do not commit a partial for-loop.
		PendingExprChain step;
		if (!captureComposedChain(step))
			return;
		m_forIncrementValueChain = step;
		commitForStatement();
		return;
	}

	if (m_composeMode == ComposeMode::ConditionLeft)
	{
		// A bool compose is a whole term on its own. Anything else continues to the comparator stage.
		// Peek the type before capturing: a refused commit must not consume the compose.
		if (composedChainPeekType() == DSLType::Bool)
		{
			if (!allowCommit)
				return; // Enter only: '&' and '|' chain on
			PendingExprChain bare;
			if (!captureComposedChain(bare))
				return;
			const PendingLogicalTerm finalTerm{ false, bare, DSLOperator::Equal, PendingExprChain{} };
			if (m_conditionValueReturnMode != ComposeMode::None)
				commitBoolValue(finalTerm);
			else
				applyConditionalStatement(finalTerm);
			return;
		}
		PendingExprChain left;
		if (!captureComposedChain(left))
			return; // keep composing
		m_conditionLeftChain = left;
		enterCompose(ComposeMode::ConditionOp, stagedConditionPrefix() + chainDisplayText(left) + " ");
		return;
	}

	if (m_composeMode == ComposeMode::ConditionOp)
	{
		const Candidate* picked = selectedCandidate();
		if (picked == nullptr)
			return;
		m_conditionOp = picked->op;
		enterChainStage(ComposeMode::ConditionRight); // right side is a chain compose; prefix derives from left + op
		return;
	}

	if (m_composeMode == ComposeMode::ConditionRight)
	{
		// Copied, not referenced: applyConditionalStatement cancels the compose (freeing m_candidates) before it builds.
		if (!allowCommit)
			return; // Enter commits; '&' and '|' chain on
		PendingExprChain right;
		if (!captureComposedChain(right))
			return; // keep composing
		const PendingLogicalTerm finalTerm{ true, m_conditionLeftChain, m_conditionOp, right };
		if (m_conditionValueReturnMode != ComposeMode::None)
		{
			commitBoolValue(finalTerm); // a value, not a header
			return;
		}
		applyConditionalStatement(finalTerm);
		return;
	}

	// Only FilterCandidates reaches here: every other mode returns in its block above.
	// Copied, not referenced: both enterCompose and applyCandidate's preceding cancelCompose free m_candidates.
	assert(m_composeMode == ComposeMode::FilterCandidates);
	const Candidate* picked = selectedCandidate();
	if (picked == nullptr)
	{
		cancelCompose();
		return;
	}
	const Candidate chosen = *picked;

	if (chosen.kind == Candidate::Kind::DeclareType)
	{
		// Staged flow: this step only picks the type. Nothing is applied to the document yet.
		m_pendingDeclareType = chosen.declareType;
		enterCompose(ComposeMode::DeclareName, oc::string(dslTypeName(chosen.declareType)) + " ");
		return;
	}

	if (chosen.kind == Candidate::Kind::DeclareFunction)
	{
		// Staged flow: nothing touches the document until commitFunctionDeclaration.
		m_pendingReturnType = DSLType::Void;
		enterCompose(ComposeMode::FunctionDeclareName, "function ");
		return;
	}

	if (chosen.kind == Candidate::Kind::Reassign)
	{
		// Staged flow: the reassignment reaches the document only once its whole value resolves (commitReassignStatement).
		// A value typed straight away ("i 1") takes the highlighted `=`.
		m_reassignTarget = chosen.refSymbol;
		m_reassignOp = DSLOperator::Assign;
		enterCompose(ComposeMode::ReassignOp, chosen.label + " ");
		return;
	}

	if (chosen.kind == Candidate::Kind::KeywordIf || chosen.kind == Candidate::Kind::KeywordWhile)
	{
		// Staged flow: if/while reach the document only once the whole condition resolves (applyConditionalStatement).
		m_conditionControl = (chosen.kind == Candidate::Kind::KeywordIf) ? DSLFlowControl::If : DSLFlowControl::While;
		m_conditionChainHeader = nullptr; // replaces the cursor line, never chain-inserts
		m_logicalTerms.clear();
		m_logicalOps.clear();
		enterChainStage(ComposeMode::ConditionLeft);
		return;
	}

	if (chosen.kind == Candidate::Kind::KeywordElse || chosen.kind == Candidate::Kind::KeywordElseIf)
	{
		// Grows the enclosing if/elseif chain from inside one of its branches. The new branch goes after it, at its level.
		DSLCodeLine* linePtr = currentLineHeadOrCancel();
		if (linePtr == nullptr)
			return;
		const int lineIndex = dslLineIndex(m_document.file, linePtr);
		const int headerIndex = (lineIndex >= 0) ? dslEnclosingBlockHeader(m_document.file, lineIndex) : -1;
		DSLSymbol* chainHead = (headerIndex >= 0) ? m_document.file.lines[headerIndex]->head() : nullptr;
		// ifexist chains an `else` but never an `elseif`.
		const DSLFlowControl chainControl = (chainHead != nullptr && chainHead->type == ST::FlowControl)
			? oc::get<DSLSymbol::FlowControl>(chainHead->data).control : DSLFlowControl::Break;
		const bool validBranch = chainControl == DSLFlowControl::If || chainControl == DSLFlowControl::ElseIf
			|| (chainControl == DSLFlowControl::IfExist && chosen.kind == Candidate::Kind::KeywordElse);
		if (!validBranch)
		{
			cancelCompose();
			return;
		}
		if (chosen.kind == Candidate::Kind::KeywordElse)
		{
			if (!allowCommit)
				return; // Enter only
			DSLCodeLine& origin = *linePtr;
			cancelCompose();
			applyElseStatement(chainHead, origin);
			return;
		}
		m_conditionControl = DSLFlowControl::ElseIf;
		m_conditionChainHeader = chainHead;
		m_conditionOriginLine = linePtr;
		m_logicalTerms.clear();
		m_logicalOps.clear();
		enterChainStage(ComposeMode::ConditionLeft);
		return;
	}

	if (chosen.kind == Candidate::Kind::KeywordFor)
	{
		// Staged flow: the for-loop reaches the document only once its variable, condition and increment resolve.
		m_forVarName.clear();
		enterCompose(ComposeMode::ForVarType, "for ");
		return;
	}

	if (chosen.kind == Candidate::Kind::KeywordForEach)
	{
		// Same staging rule: nothing lands until the whole header resolves.
		m_forEachElementName.clear();
		m_forEachElementType = DSLType::Void;
		m_forEachRef = false;
		enterCompose(ComposeMode::ForEachType, forEachTypeStagePrefix());
		return;
	}

	if (chosen.kind == Candidate::Kind::KeywordIfExist)
	{
		m_ifExistName.clear();
		m_ifExistType = DSLType::Void;
		m_ifExistRef = false;
		m_ifExistContainerChain = PendingExprChain{};
		enterCompose(ComposeMode::IfExistType, ifExistTypeStagePrefix());
		return;
	}

	if (chosen.kind == Candidate::Kind::KeywordReturn)
	{
		// In a value-returning function, `return` stages its value first. A Void function's bare `return` commits at once.
		const SyntaxSpan* span = currentSpan(m_formatted, m_cursorLine, m_cursorSpan);
		if (span != nullptr && span->slot.line != nullptr
			&& AutoCompleteRules::enclosingFunctionReturnType(*span->slot.line, m_document.file) != DSLType::Void)
		{
			enterChainStage(ComposeMode::ReturnValue);
			return;
		}
	}

	if (isParameterizedFunction(chosen))
	{
		// A parameterized call statement stages its arguments first (CallArgValue).
		CallStage& stage = m_callStack.emplace_back();
		stage.func = chosen.refSymbol;
		stage.returnMode = ComposeMode::None; // a statement call
		m_exprStack.assign(1, ExprFrame{});
		m_exprHasPendingGroup = false;
		enterCompose(ComposeMode::CallArgValue, callStagePrefix());
		return;
	}

	if (!allowCommit)
		return; // Enter only: the rest commits the statement
	cancelCompose(); // clears state before applyCandidate mutates the document
	applyCandidate(chosen);
}

// Creates a symbol owned by `line`. Symbols are pushed post-order (see DSL.ixx): a statement's head comes last.
DSLSymbol* ScriptEditor::pushSymbol(DSLCodeLine& line, DSLSymbol::SymbolType type, DSLSymbol::Data data)
{
	auto symbol = oc::make_unique<DSLSymbol>();
	symbol->type = type;
	symbol->data = oc::move(data);
	symbol->line = &line;
	DSLSymbol* ptr = symbol.get();
	line.symbols.push_back(oc::move(symbol));
	return ptr;
}

// The line of the cursor's LineHead slot. Cancels the compose and returns nullptr when there is none.
DSLCodeLine* ScriptEditor::currentLineHeadOrCancel()
{
	const SyntaxSpan* span = currentSpan(m_formatted, m_cursorLine, m_cursorSpan);
	if (span == nullptr || span->slot.kind != SlotRef::Kind::LineHead || span->slot.line == nullptr)
	{
		cancelCompose();
		return nullptr;
	}
	return span->slot.line;
}

// Builds a value symbol from a value-slot candidate. Shared by applyCandidate and the declare-variable commit.
DSLSymbol* ScriptEditor::buildValueFromCandidate(const Candidate& candidate, DSLCodeLine& line)
{
	switch (candidate.kind)
	{
	case Candidate::Kind::KeywordTrue:
		return pushSymbol(line, ST::Constant, DSLSymbol::Constant{ DSLType::Bool, "true" });
	case Candidate::Kind::KeywordFalse:
		return pushSymbol(line, ST::Constant, DSLSymbol::Constant{ DSLType::Bool, "false" });
	case Candidate::Kind::Variable:
		// A null refSymbol is the SENTINEL loop variable of a staged for-loop; m_forBuildLoopVar supplies it at commit.
		if (candidate.refSymbol == nullptr && m_forBuildLoopVar == nullptr)
			return pushSymbol(line, ST::Placeholder, DSLSymbol::Placeholder{ candidate.declareType }); // defensive -- shouldn't occur
		return pushSymbol(line, ST::VariableReference,
			DSLSymbol::VariableReference{ candidate.refSymbol != nullptr ? candidate.refSymbol : m_forBuildLoopVar });
	case Candidate::Kind::Function:
	{
		const DSLSymbol::FunctionDeclaration& callee = oc::get<DSLSymbol::FunctionDeclaration>(candidate.refSymbol->data);
		oc::vector<DSLSymbol::CallArgument> args;
		for (DSLSymbol* param : callee.parameterVarDeclarations)
		{
			const DSLSymbol::VariableDeclaration& p = oc::get<DSLSymbol::VariableDeclaration>(param->data);
			const DSLType pType = oc::get<DSLSymbol::TypeDeclaration>(p.typeSymbol->data).type;
			DSLSymbol* argPlaceholder = pushSymbol(line, ST::Placeholder, DSLSymbol::Placeholder{ pType });
			// Positional builtins (vec3(...)) take a null parameter; named ones identify the parameter they fill.
			args.push_back(DSLSymbol::CallArgument{ callee.isPositionalCall ? nullptr : param, argPlaceholder });
		}
		// A dot-call carries its receiver chain.
		DSLSymbol* receiverRef = (candidate.receiver != nullptr)
			? buildReceiverChain(candidate.receiver, candidate.receiverPath, line) : nullptr;
		return pushSymbol(line, ST::FunctionCall, DSLSymbol::FunctionCall{ candidate.refSymbol, receiverRef, args });
	}
	case Candidate::Kind::Member:
		// refSymbol = the chain's ROOT declaration; label = the dotted member path ("pos" / "pos.x").
		return buildReceiverChain(candidate.refSymbol, candidate.label, line);
	case Candidate::Kind::Literal:
		// A string literal's label carries its quotes for display; the stored Constant holds the CONTENT
		// (rendering re-adds the quotes).
		if (candidate.declareType == DSLType::String)
			return pushSymbol(line, ST::Constant,
				DSLSymbol::Constant{ DSLType::String, candidate.label.substr(1, candidate.label.size() - 2) });
		return pushSymbol(line, ST::Constant, DSLSymbol::Constant{ candidate.declareType, candidate.label });
	default:
		return nullptr; // statement-only kinds (If/While/Return/Break/DeclareType) never reach here
	}
}

// Fills a LineHead slot with a new local declaration, built in one step. An unresolved initializer stays a placeholder:
// free text is never accepted as a constant ("bla" must not become a Float).
void ScriptEditor::applyDeclareVariable(const oc::string& name, DSLType type, const oc::vector<PendingExprTerm>& terms,
	const oc::vector<DSLOperator>& ops, DSLCodeLine& line)
{
	line.symbols.clear();

	DSLSymbol* typeDecl = pushSymbol(line, ST::TypeDeclaration, DSLSymbol::TypeDeclaration{ type });
	DSLSymbol* value = resolveValueOrPlaceholder(type, terms, ops, line);
	pushSymbol(line, ST::VariableDeclaration, DSLSymbol::VariableDeclaration{ name, typeDecl, value });
	selectExpressionTail(value); // cursor lands at the end of the value
}

// Re-commits an existing declaration in place: the same VariableDeclaration symbol keeps every reference to it.
void ScriptEditor::commitRedeclare(const oc::vector<PendingExprTerm>& terms, const oc::vector<DSLOperator>& ops)
{
	DSLSymbol* target = m_redeclareTarget;
	const DSLType type = m_pendingDeclareType;
	const oc::string name = m_pendingDeclareName;
	cancelCompose();
	if (target == nullptr || target->line == nullptr)
		return;
	DSLCodeLine& line = *target->line;
	DSLSymbol* originalHead = line.head();

	DSLSymbol* value = resolveValueOrPlaceholder(type, terms, ops, line);
	DSLSymbol::VariableDeclaration& decl = oc::get<DSLSymbol::VariableDeclaration>(target->data);
	decl.name = name;
	decl.initialValue = value;

	restoreHeadAndCollect(line, originalHead);
	selectExpressionTail(value);
}

// Shared by applyDeclareVariable, commitReassignStatement and commitForStatement.
DSLSymbol* ScriptEditor::resolveValueOrPlaceholder(DSLType type, const oc::vector<PendingExprTerm>& terms,
	const oc::vector<DSLOperator>& ops, DSLCodeLine& line)
{
	if (!terms.empty())
		return buildExpressionFromTerms(terms, ops, line);
	return pushSymbol(line, ST::Placeholder, DSLSymbol::Placeholder{ type });
}

// A parenthesized group becomes a nested `grouped` Expression chain. Authored parens are always kept: the ')' span
// is the edit anchor for chaining after the parens, even where they are redundant.
DSLSymbol* ScriptEditor::buildExpressionTerm(const PendingExprTerm& term, DSLCodeLine& line)
{
	if (!term.isGroup)
	{
		// A resolved call carries its staged arguments, never placeholders.
		if (!term.callArgs.empty())
			return buildCallFromStagedArgs(term.candidate.refSymbol, term.candidate.receiver, term.candidate.receiverPath,
				term.callArgs, line);
		return buildValueFromCandidate(term.candidate, line);
	}
	DSLSymbol* built = buildExpressionFromTerms(term.groupTerms, term.groupOps, line);
	if (built != nullptr && built->type == ST::Expression)
	{
		oc::get<DSLSymbol::Expression>(built->data).grouped = true; // one level of parens
		return built;
	}
	return pushSymbol(line, ST::Expression, DSLSymbol::Expression{ { built }, {}, /*grouped*/ true });
}

// Builds one FLAT Expression chain from terms and ops, stored as authored: precedence is applied by the transpiler.
// `terms` must be non-empty. A single plain term returns unwrapped; a single group keeps its parens.
DSLSymbol* ScriptEditor::buildExpressionFromTerms(const oc::vector<PendingExprTerm>& terms, const oc::vector<DSLOperator>& ops, DSLCodeLine& line)
{
	if (terms.size() == 1)
		return buildExpressionTerm(terms[0], line); // a lone group keeps its parens

	oc::vector<DSLSymbol*> built;
	built.reserve(terms.size());
	for (const PendingExprTerm& term : terms)
		built.push_back(buildExpressionTerm(term, line));
	return pushSymbol(line, ST::Expression, DSLSymbol::Expression{ built, ops });
}

// Renders a term to text, recursively for groups. Feeds the live compose preview (exprComposePrefixFromStack).
oc::string ScriptEditor::exprTermText(const PendingExprTerm& term) const
{
	if (!term.isGroup)
	{
		// A resolved call shows its staged arguments, as the committed call does (Syntax::renderSymbol).
		if (!term.callArgs.empty())
		{
			const DSLSymbol::FunctionDeclaration& callee = oc::get<DSLSymbol::FunctionDeclaration>(term.candidate.refSymbol->data);
			oc::string text = (term.candidate.receiver != nullptr
				? oc::get<DSLSymbol::VariableDeclaration>(term.candidate.receiver->data).name + "."
					+ (term.candidate.receiverPath.empty() ? oc::string() : term.candidate.receiverPath + ".")
				: oc::string())
				+ term.candidate.label + "(";
			for (size_t i = 0; i < term.callArgs.size(); ++i)
			{
				if (i > 0)
					text += ", ";
				// Variadic extras sit past the declared parameters and show as bare positional values.
				if (!callee.isPositionalCall && i < callee.parameterVarDeclarations.size())
				{
					const DSLSymbol::VariableDeclaration& param = oc::get<DSLSymbol::VariableDeclaration>(callee.parameterVarDeclarations[i]->data);
					if (param.isRef)
						text += "ref ";
					text += oc::string(dslTypeName(oc::get<DSLSymbol::TypeDeclaration>(param.typeSymbol->data).type)) + " " + param.name + " = ";
				}
				text += chainDisplayText(term.callArgs[i]);
			}
			return text + ")";
		}
		return candidateDisplayText(term.candidate);
	}
	oc::string inner;
	for (size_t i = 0; i < term.groupTerms.size(); ++i)
	{
		if (i > 0)
			inner += " " + oc::string(dslOperatorText(term.groupOps[i - 1])) + " ";
		inner += exprTermText(term.groupTerms[i]);
	}
	return "(" + inner + ")";
}

oc::string ScriptEditor::exprBasePrefixFor(ComposeMode mode) const
{
	if (mode == ComposeMode::DeclareValue)
		return oc::string(dslTypeName(m_pendingDeclareType)) + " " + m_pendingDeclareName + " = ";
	if (mode == ComposeMode::ReassignValue && m_reassignTarget != nullptr)
	{
		// A re-edit keeps the statement's own operator. A new reassignment shows the ReassignOp pick.
		const char* opText = (m_reassignEditExpr != nullptr)
			? dslOperatorText(oc::get<DSLSymbol::Expression>(m_reassignEditExpr->data).operators[0])
			: dslOperatorText(m_reassignOp);
		oc::string target = oc::get<DSLSymbol::VariableDeclaration>(m_reassignTarget->data).name;
		if (!m_reassignMemberPath.empty())
			target += "." + joinedMemberPath(m_reassignMemberPath); // a member-assign statement ("self.pos.x = ...")
		return target + " " + opText + " ";
	}
	// An insert shows the anchor and the operator that started it; a replacement shows only the segment.
	if (mode == ComposeMode::EditExpr && m_editInsert)
		return m_editAnchorText + " " + oc::string(dslOperatorText(m_editLeadOp)) + " ";
	if (mode == ComposeMode::ReturnValue)
		return "return ";
	// Prefixes are always derived, so typing, chaining and Backspace cannot drift apart.
	if (mode == ComposeMode::ConditionLeft)
		return stagedConditionPrefix();
	if (mode == ComposeMode::ConditionRight)
		return stagedConditionPrefix() + chainDisplayText(m_conditionLeftChain) + " " + dslOperatorText(m_conditionOp) + " ";
	if (mode == ComposeMode::ForVarValue)
		return forVarPrefix();
	if (mode == ComposeMode::ForConditionLeft)
		return forVarDeclPrefix() + ", ";
	if (mode == ComposeMode::ForConditionValue)
		return forVarDeclPrefix() + ", " + chainDisplayText(m_forConditionLeftChain) + " " + m_forConditionOpCandidate.label + " ";
	if (mode == ComposeMode::ForIncrementValue)
		return forConditionPrefix() + ", " + m_forVarName + " " + m_forIncrementOpCandidate.label + " ";
	if (mode == ComposeMode::ForEachSource)
		return forEachPrefix();
	if (mode == ComposeMode::IfExistSource)
		return ifExistPrefix();
	if (mode == ComposeMode::IfExistKey)
		return ifExistKeyPrefix();
	// Cached per stage in CallStage::outerLeadText, so this never recurses into nested calls.
	if (mode == ComposeMode::CallArgValue)
		return callStagePrefix();
	return oc::string();
}

oc::string ScriptEditor::exprBasePrefix() const
{
	return exprBasePrefixFor(m_composeMode);
}

oc::string ScriptEditor::conditionFlowBasePrefix() const
{
	return (m_conditionValueReturnMode != ComposeMode::None)
		? exprBasePrefixFor(m_conditionValueReturnMode)
		: oc::string(conditionKeywordPrefix(m_conditionControl));
}

DSLSymbol* ScriptEditor::conditionValueExcludeVariable() const
{
	switch (m_conditionValueReturnMode)
	{
	case ComposeMode::DeclareValue:
		return m_redeclareTarget; // null for a new declaration
	case ComposeMode::EditExpr:
		return (m_editSlot.kind == SlotRef::Kind::VariableDeclarationInitialValue) ? m_editSlot.parent : nullptr;
	default:
		return nullptr; // ReassignValue (and everything else): self-reference is legitimate or not applicable
	}
}

DSLSymbol* ScriptEditor::callArgExcludeVariable() const
{
	if (m_redeclareTarget != nullptr)
		return m_redeclareTarget;
	if (m_editSlot.kind == SlotRef::Kind::VariableDeclarationInitialValue)
		return m_editSlot.parent;
	return nullptr;
}

// The staged logical chain so far, ending in a dangling && or || (e.g. "if i > 0 && ").
oc::string ScriptEditor::stagedConditionPrefix() const
{
	oc::string text = conditionFlowBasePrefix();
	for (size_t i = 0; i < m_logicalTerms.size(); ++i)
	{
		const PendingLogicalTerm& term = m_logicalTerms[i];
		text += term.isComparison
			? chainDisplayText(term.left) + " " + dslOperatorText(term.comparator) + " " + chainDisplayText(term.right)
			: chainDisplayText(term.left);
		text += oc::string(" ") + dslOperatorText(m_logicalOps[i]) + " ";
	}
	return text;
}

// One comparison or bare value, or the flat &&/|| chain of them.
DSLSymbol* ScriptEditor::buildStagedBool(const oc::vector<PendingLogicalTerm>& terms, const oc::vector<DSLOperator>& ops,
	const PendingLogicalTerm& finalTerm, DSLCodeLine& line)
{
	auto buildTerm = [&](const PendingLogicalTerm& term) -> DSLSymbol*
	{
		if (!term.isComparison)
			return buildExpressionFromTerms(term.left.terms, term.left.ops, line);
		DSLSymbol* left = buildExpressionFromTerms(term.left.terms, term.left.ops, line);
		DSLSymbol* right = buildExpressionFromTerms(term.right.terms, term.right.ops, line);
		return pushSymbol(line, ST::Expression, DSLSymbol::Expression{ { left, right }, { term.comparator } });
	};

	oc::vector<DSLSymbol*> built;
	built.reserve(terms.size() + 1);
	for (const PendingLogicalTerm& term : terms)
		built.push_back(buildTerm(term));
	built.push_back(buildTerm(finalTerm));
	if (built.size() == 1)
		return built[0];
	return pushSymbol(line, ST::Expression, DSLSymbol::Expression{ built, ops });
}

// Rebuilt from m_exprStack after every state change, never patched by hand.
oc::string ScriptEditor::exprComposePrefixFromStack() const
{
	oc::string text;
	for (size_t depth = 0; depth < m_exprStack.size(); ++depth)
	{
		if (depth > 0)
			text += "(";
		const ExprFrame& frame = m_exprStack[depth];
		for (size_t i = 0; i < frame.terms.size(); ++i)
		{
			if (i > 0)
				text += " " + oc::string(dslOperatorText(frame.ops[i - 1])) + " ";
			text += exprTermText(frame.terms[i]);
		}
		if (!frame.ops.empty() && frame.ops.size() == frame.terms.size())
			text += " " + oc::string(dslOperatorText(frame.ops.back())) + " ";
	}
	if (m_exprHasPendingGroup)
		text += exprTermText(m_exprPendingGroup);
	return text;
}

bool ScriptEditor::exprTryFinalize(oc::vector<PendingExprTerm>& outTerms, oc::vector<DSLOperator>& outOps)
{
	if (m_exprStack.size() != 1)
		return false;

	ExprFrame& top = m_exprStack[0];
	if (m_exprHasPendingGroup)
	{
		top.terms.push_back(m_exprPendingGroup);
		m_exprHasPendingGroup = false;
	}
	else if (top.ops.size() == top.terms.size()) // awaiting a term: either the very first one, or a dangling operator
	{
		const Candidate* picked = selectedCandidate();
		if (picked != nullptr && isParameterizedFunction(*picked))
			return false; // a parameterized call must stage its arguments first
		if (picked != nullptr)
			top.terms.push_back(PendingExprTerm{ false, *picked, {}, {} });
		else if (!top.terms.empty() || !top.ops.empty())
			return false;
		// else: nothing typed. Every commit path refuses an empty value.
	}

	outTerms = top.terms;
	outOps = top.ops;
	return true;
}

oc::string ScriptEditor::chainDisplayText(const PendingExprChain& chain) const
{
	oc::string text;
	for (size_t i = 0; i < chain.terms.size(); ++i)
	{
		if (i > 0)
			text += " " + oc::string(dslOperatorText(chain.ops[i - 1])) + " ";
		text += exprTermText(chain.terms[i]);
	}
	return text;
}

bool ScriptEditor::captureComposedChain(PendingExprChain& out)
{
	return exprTryFinalize(out.terms, out.ops) && !out.terms.empty();
}

// Everything but the last term rests in the stack; the last term reopens in the box.
void ScriptEditor::restoreChainIntoCompose(const PendingExprChain& chain)
{
	ExprFrame frame{ chain.terms, chain.ops };
	PendingExprTerm last = oc::move(frame.terms.back());
	frame.terms.pop_back();
	m_exprStack.assign(1, oc::move(frame));
	m_exprHasPendingGroup = false;
	m_pendingWord.clear();
	restoreTermIntoBox(oc::move(last));
}

bool ScriptEditor::tryRestoreMemberTermIntoMemberSelect(const PendingExprTerm& term)
{
	if (term.isGroup || !term.callArgs.empty() || term.candidate.kind != Candidate::Kind::Member
		|| term.candidate.refSymbol == nullptr)
		return false;
	// The label is the dotted path from refSymbol. The last segment becomes the typed word; the rest re-walks as the receiver path.
	const oc::string& path = term.candidate.label;
	const size_t lastDot = path.rfind('.');
	enterMemberSelect(term.candidate.refSymbol);
	if (lastDot != oc::string::npos)
		restoreMemberPath(path.substr(0, lastDot));
	m_pendingWord = (lastDot == oc::string::npos) ? path : path.substr(lastDot + 1);
	refreshCandidates();
	return true;
}

// A group or a resolved call re-opens as the pending term; a plain candidate re-opens as its typed text.
void ScriptEditor::restoreTermIntoBox(PendingExprTerm&& term)
{
	// Derived here, once for every restore. Callers must not recompute it: that overwrites the member picker's prefix.
	m_composePrefix = exprBasePrefix() + exprComposePrefixFromStack();
	// A member chain reopens in its member picker: the only state it can be extended or peeled apart from.
	if (tryRestoreMemberTermIntoMemberSelect(term))
		return;
	if (term.isGroup || !term.callArgs.empty()
		|| term.candidate.receiver != nullptr || term.candidate.kind == Candidate::Kind::Member)
	{
		m_exprPendingGroup = oc::move(term);
		m_exprHasPendingGroup = true;
	}
	else
	{
		m_pendingWord = term.candidate.label;
	}
}

// The single entry point into every chain-composing stage.
void ScriptEditor::enterChainStage(ComposeMode mode, const PendingExprChain* restore)
{
	m_exprStack.assign(1, ExprFrame{});
	m_exprHasPendingGroup = false;
	enterCompose(mode, "");
	if (restore != nullptr && !restore->terms.empty())
		restoreChainIntoCompose(*restore);
	if (m_composeMode != mode)
		return; // MemberSelect owns the prefix now
	m_composePrefix = exprBasePrefix() + exprComposePrefixFromStack();
	refreshCandidates();
}

DSLType ScriptEditor::composedChainPeekType() const
{
	if (!m_exprStack.empty() && !m_exprStack[0].terms.empty())
		return chainElementType(m_exprStack[0].terms);
	if (m_exprHasPendingGroup)
	{
		return m_exprPendingGroup.isGroup ? chainElementType(m_exprPendingGroup.groupTerms)
		                                  : candidateValueType(m_exprPendingGroup.candidate); // a resolved call
	}
	const Candidate* picked = selectedCandidate();
	return picked != nullptr ? candidateValueType(*picked) : DSLType::Void;
}

bool ScriptEditor::isChainComposeMode() const
{
	switch (m_composeMode)
	{
	case ComposeMode::DeclareValue:
	case ComposeMode::ReassignValue:
	case ComposeMode::EditExpr:
	case ComposeMode::ForVarValue:
	case ComposeMode::ReturnValue:
	case ComposeMode::ConditionLeft:
	case ComposeMode::ConditionRight:
	case ComposeMode::ForConditionLeft:
	case ComposeMode::ForConditionValue:
	case ComposeMode::ForIncrementValue:
	case ComposeMode::ForEachSource:
	case ComposeMode::IfExistSource:
	case ComposeMode::IfExistKey:
	case ComposeMode::CallArgValue:
		return true;
	default:
		return false;
	}
}

PendingExprChain ScriptEditor::loopVarSeedChain() const
{
	PendingExprChain seed;
	seed.terms.assign(1, PendingExprTerm{ false, Candidate{ m_forVarName, Candidate::Kind::Variable, nullptr, m_forVarType }, {}, {} });
	return seed;
}

DSLType ScriptEditor::resolveMemberType(DSLType receiverType, const oc::string& name) const
{
	if (receiverType == DSLType::ScriptData)
	{
		const DSLDataField* field = dslFindDataField(m_document.dataFields, name);
		return field != nullptr ? field->type : DSLType::Void;
	}
	if (receiverType == DSLType::ScriptEvents)
		return dslFindEventIndex(m_document.eventNames, name) >= 0 ? DSLType::Int : DSLType::Void;
	const BindingMember* member = m_bindings.findMember(receiverType, name);
	return member != nullptr ? member->type : DSLType::Void;
}

bool ScriptEditor::isMemberPathWritable() const
{
	if (m_memberReceiver == nullptr)
		return true;
	DSLType type = declaredTypeOf(m_memberReceiver);
	for (const oc::string& segment : m_memberPath)
	{
		if (type == DSLType::ScriptData)
		{
			// The script's own storage: its fields are always writable, even under a read-only `data` hop
			// (the same exception receiverCandidates and ScriptLoader make).
			const DSLDataField* field = dslFindDataField(m_document.dataFields, segment);
			if (field == nullptr)
				return false;
			type = field->type;
			continue;
		}
		if (type == DSLType::ScriptEvents)
			return false; // an event index is a compile-time constant -- nothing under it is assignable
		const BindingMember* member = m_bindings.findMember(type, segment);
		if (member == nullptr || !member->writable)
			return false; // unknown segments are read-only
		type = member->type;
	}
	return true;
}

DSLType ScriptEditor::reassignTargetType() const
{
	if (m_reassignTarget == nullptr)
		return DSLType::Void;
	DSLType type = declaredTypeOf(m_reassignTarget);
	// A member-assign statement's value composes against the written MEMBER's type, not the root's.
	for (const oc::string& segment : m_reassignMemberPath)
		type = resolveMemberType(type, segment);
	return type;
}

// Fills a statement slot with `name = value` for an EXISTING variable (m_reassignTarget). Built in one shot.
void ScriptEditor::commitReassignStatement(const oc::vector<PendingExprTerm>& terms, const oc::vector<DSLOperator>& ops)
{
	DSLCodeLine* linePtr = currentLineHeadOrCancel();
	if (linePtr == nullptr)
		return;
	DSLCodeLine& line = *linePtr;
	DSLSymbol* target = m_reassignTarget;
	const oc::string memberPath = joinedMemberPath(m_reassignMemberPath);
	const DSLType targetType = reassignTargetType();
	const DSLOperator assignOp = m_reassignOp;
	cancelCompose();

	line.symbols.clear();

	DSLSymbol* value = resolveValueOrPlaceholder(targetType, terms, ops, line);
	DSLSymbol* targetRef = buildReceiverChain(target, memberPath, line);
	pushSymbol(line, ST::Expression, DSLSymbol::Expression{ { targetRef, value }, { assignOp } });

	selectExpressionTail(value);
}

// Re-commits an edited assignment (m_reassignEditExpr): only the right-hand value swaps. Target and operator stay.
void ScriptEditor::commitReassignInPlace(const oc::vector<PendingExprTerm>& terms, const oc::vector<DSLOperator>& ops)
{
	DSLSymbol* expr = m_reassignEditExpr;
	const DSLType targetType = reassignTargetType();
	cancelCompose();
	if (expr == nullptr || expr->line == nullptr)
		return;
	DSLCodeLine& line = *expr->line;
	DSLSymbol* originalHead = line.head();

	DSLSymbol* value = resolveValueOrPlaceholder(targetType, terms, ops, line);
	oc::get<DSLSymbol::Expression>(expr->data).operands[1] = value;

	restoreHeadAndCollect(line, originalHead);
	selectExpressionTail(value);
}

// Final Backspace of a re-edit flow: leaves a selected blank statement placeholder.
// Callers cancel the compose FIRST (this destroys symbols the compose state may still name).
void ScriptEditor::clearLineToBlankStatement(DSLCodeLine& line)
{
	line.symbols.clear();
	m_pendingSelectTarget = seedStatementPlaceholder(line);
}

// Commits `if a op b` / `while a op b` in one shot. Nothing touches the document until every part is in hand.
// Replaces the statement's LineHead slot wholesale.
void ScriptEditor::applyConditionalStatement(const PendingLogicalTerm& finalTerm)
{
	const oc::vector<PendingLogicalTerm> logicalTerms = m_logicalTerms; // captured -- cancelCompose clears them
	const oc::vector<DSLOperator> logicalOps = m_logicalOps;

	// A new elseif (m_conditionChainHeader): the origin line is consumed, and the header inserts after the enclosing block.
	if (m_conditionChainHeader != nullptr)
	{
		DSLSymbol* chainHead = m_conditionChainHeader;
		DSLCodeLine* origin = m_conditionOriginLine;
		const DSLFlowControl control = m_conditionControl;
		cancelCompose();
		if (chainHead->line == nullptr)
			return;
		auto& lines = m_document.file.lines;
		if (origin != nullptr)
		{
			const int originIndex = dslLineIndex(m_document.file, origin);
			if (originIndex >= 0)
				lines.erase(lines.begin() + originIndex); // erased first: it sits inside the branch's block
		}
		const int headerIndex = dslLineIndex(m_document.file, chainHead->line);
		if (headerIndex < 0)
			return;
		const int headerScope = lines[headerIndex]->scopeLevel;
		DSLCodeLine& newLine = insertLineAfter(*lines[dslBlockEnd(m_document.file, headerIndex) - 1], headerScope);
		DSLSymbol* condition = buildStagedBool(logicalTerms, logicalOps, finalTerm, newLine);
		pushSymbol(newLine, ST::FlowControl, DSLSymbol::FlowControl{ control, condition });
		m_pendingSelectTarget = seedStatementPlaceholder(insertLineAfter(newLine, headerScope + 1));
		return;
	}

	// A re-edit (m_flowEditLine) rebuilds the header on its own line, not at the cursor.
	DSLCodeLine* linePtr = (m_flowEditLine != nullptr) ? m_flowEditLine : currentLineHeadOrCancel();
	if (linePtr == nullptr)
		return;
	DSLCodeLine& line = *linePtr;
	const bool reedit = (m_flowEditLine != nullptr);
	const DSLFlowControl control = m_conditionControl;
	cancelCompose();

	line.symbols.clear(); // a condition owns no declarations, so this is safe for a re-edit too

	DSLSymbol* condition = buildStagedBool(logicalTerms, logicalOps, finalTerm, line);
	pushSymbol(line, ST::FlowControl, DSLSymbol::FlowControl{ control, condition });

	if (reedit)
	{
		selectExpressionTail(condition);
		return;
	}

	// Land inside the new block's body, not on the header.
	m_pendingSelectTarget = seedStatementPlaceholder(insertLineAfter(line, line.scopeLevel + 1));
}

// Commits a staged bool value through the shape of its originating mode (m_conditionValueReturnMode).
void ScriptEditor::commitBoolValue(const PendingLogicalTerm& finalTerm)
{
	const ComposeMode returnMode = m_conditionValueReturnMode;
	const oc::vector<PendingLogicalTerm> logicalTerms = m_logicalTerms; // captured -- cancelCompose clears them
	const oc::vector<DSLOperator> logicalOps = m_logicalOps;

	auto buildComparison = [&](DSLCodeLine& line) -> DSLSymbol*
	{
		return buildStagedBool(logicalTerms, logicalOps, finalTerm, line);
	};

	if (returnMode == ComposeMode::DeclareValue)
	{
		if (m_redeclareTarget != nullptr)
		{
			DSLSymbol* target = m_redeclareTarget;
			const oc::string name = m_pendingDeclareName;
			cancelCompose();
			if (target->line == nullptr)
				return;
			DSLCodeLine& line = *target->line;
			DSLSymbol* originalHead = line.head();
			DSLSymbol* comparison = buildComparison(line);
			DSLSymbol::VariableDeclaration& decl = oc::get<DSLSymbol::VariableDeclaration>(target->data);
			decl.name = name;
			decl.initialValue = comparison;
			restoreHeadAndCollect(line, originalHead);
			selectExpressionTail(comparison);
			return;
		}
		DSLCodeLine* linePtr = currentLineHeadOrCancel();
		if (linePtr == nullptr)
			return;
		DSLCodeLine& line = *linePtr;
		const oc::string name = m_pendingDeclareName;
		const DSLType type = m_pendingDeclareType;
		cancelCompose();
		line.symbols.clear();
		DSLSymbol* typeDecl = pushSymbol(line, ST::TypeDeclaration, DSLSymbol::TypeDeclaration{ type });
		DSLSymbol* comparison = buildComparison(line);
		pushSymbol(line, ST::VariableDeclaration, DSLSymbol::VariableDeclaration{ name, typeDecl, comparison });
		selectExpressionTail(comparison);
		return;
	}

	if (returnMode == ComposeMode::ReassignValue)
	{
		if (m_reassignEditExpr != nullptr)
		{
			DSLSymbol* expr = m_reassignEditExpr;
			cancelCompose();
			if (expr->line == nullptr)
				return;
			DSLCodeLine& line = *expr->line;
			DSLSymbol* originalHead = line.head();
			DSLSymbol* comparison = buildComparison(line);
			oc::get<DSLSymbol::Expression>(expr->data).operands[1] = comparison;
			restoreHeadAndCollect(line, originalHead);
			selectExpressionTail(comparison);
			return;
		}
		DSLCodeLine* linePtr = currentLineHeadOrCancel();
		if (linePtr == nullptr)
			return;
		DSLCodeLine& line = *linePtr;
		DSLSymbol* target = m_reassignTarget;
		const DSLOperator assignOp = m_reassignOp;
		cancelCompose();
		line.symbols.clear();
		DSLSymbol* comparison = buildComparison(line);
		DSLSymbol* targetRef = pushSymbol(line, ST::VariableReference, DSLSymbol::VariableReference{ target });
		pushSymbol(line, ST::Expression, DSLSymbol::Expression{ { targetRef, comparison }, { assignOp } });
		selectExpressionTail(comparison);
		return;
	}

	if (returnMode == ComposeMode::ReturnValue)
	{
		DSLCodeLine* linePtr = (m_flowEditLine != nullptr) ? m_flowEditLine : currentLineHeadOrCancel();
		if (linePtr == nullptr)
			return;
		DSLCodeLine& line = *linePtr;
		cancelCompose();
		line.symbols.clear();
		DSLSymbol* comparison = buildComparison(line);
		pushSymbol(line, ST::FlowControl, DSLSymbol::FlowControl{ DSLFlowControl::Return, comparison });
		selectExpressionTail(comparison);
		return;
	}

	const SlotRef slot = m_editSlot;
	DSLSymbol* chainExpr = m_editChainExpr;
	const int operandIndex = m_editOperandIndex;
	cancelCompose();
	if (slot.line == nullptr)
		return;
	DSLCodeLine& line = *slot.line;
	DSLSymbol* originalHead = line.head();
	DSLSymbol* comparison = buildComparison(line);
	if (chainExpr != nullptr)
		oc::get<DSLSymbol::Expression>(chainExpr->data).operands[operandIndex] = comparison;
	else
		writeSlot(slot, comparison);
	restoreHeadAndCollect(line, originalHead);
	selectExpressionTail(comparison);
}

// `else` picked on a blank statement inside an if/elseif branch: appends at the end of the whole chain.
void ScriptEditor::applyElseStatement(DSLSymbol* chainHead, DSLCodeLine& originLine)
{
	auto& lines = m_document.file.lines;
	const int originIndex = dslLineIndex(m_document.file, &originLine);
	if (originIndex >= 0)
		lines.erase(lines.begin() + originIndex); // erased first: it sits inside the branch's block

	int branchIndex = (chainHead->line != nullptr) ? dslLineIndex(m_document.file, chainHead->line) : -1;
	if (branchIndex < 0)
		return;
	const int headerScope = lines[branchIndex]->scopeLevel;
	while (true)
	{
		const int next = dslBlockEnd(m_document.file, branchIndex);
		if (next >= static_cast<int>(lines.size()) || lines[next]->scopeLevel != headerScope)
			break;
		const DSLSymbol* nextHead = lines[next]->head();
		if (nextHead == nullptr || nextHead->type != ST::FlowControl)
			break;
		const DSLFlowControl control = oc::get<DSLSymbol::FlowControl>(nextHead->data).control;
		if (control != DSLFlowControl::ElseIf && control != DSLFlowControl::Else)
			break;
		branchIndex = next;
	}

	DSLCodeLine& elseLine = insertLineAfter(*lines[dslBlockEnd(m_document.file, branchIndex) - 1], headerScope);
	pushSymbol(elseLine, ST::FlowControl, DSLSymbol::FlowControl{ DSLFlowControl::Else, nullptr });
	m_pendingSelectTarget = seedStatementPlaceholder(insertLineAfter(elseLine, headerScope + 1));
}

// "function name(type0 name0, ..." -- rebuilt from the pending state on every stage change, never hand-patched.
oc::string ScriptEditor::functionDeclarePrefix() const
{
	oc::string text = "function " + m_pendingFunctionName + "(";
	for (size_t i = 0; i < m_pendingParamNames.size(); ++i)
	{
		if (i > 0)
			text += ", ";
		if (m_pendingParamRefs[i])
			text += "ref ";
		text += oc::string(dslTypeName(m_pendingParamTypes[i])) + " " + m_pendingParamNames[i];
	}
	return text;
}

// The TYPE stage's lead-in: the resolved prefix plus this parameter's own "ref ".
oc::string ScriptEditor::paramTypeStagePrefix() const
{
	return functionDeclarePrefix() + (m_pendingParamNames.empty() ? "" : ", ") + (m_pendingParamRef ? "ref " : "");
}

oc::string ScriptEditor::currentParamPrefix() const
{
	return paramTypeStagePrefix() + dslTypeName(m_pendingParamType) + " ";
}

bool ScriptEditor::isPendingParamNameTaken(const oc::string& name) const
{
	if (AutoCompleteRules::isReservedWord(name))
		return true;
	for (const oc::string& existing : m_pendingParamNames)
		if (existing == name)
			return true;
	return false;
}

// Commits a new `function name(type0 name0, ...)` in one shot, once every parameter is in hand. The body is
// seeded one scope level deeper.
void ScriptEditor::commitFunctionDeclaration()
{
	if (m_flowEditLine != nullptr)
	{
		commitFunctionRedeclare();
		return;
	}

	DSLCodeLine* linePtr = currentLineHeadOrCancel();
	if (linePtr == nullptr)
		return;
	DSLCodeLine& line = *linePtr;
	const oc::string name = m_pendingFunctionName;
	const oc::vector<DSLType> paramTypes = m_pendingParamTypes;
	const oc::vector<oc::string> paramNames = m_pendingParamNames;
	const DSLType returnType = m_pendingReturnType;
	cancelCompose();

	line.symbols.clear();

	oc::vector<DSLSymbol*> params;
	for (size_t i = 0; i < paramNames.size(); ++i)
	{
		DSLSymbol* typeDecl = pushSymbol(line, ST::TypeDeclaration, DSLSymbol::TypeDeclaration{ paramTypes[i] });
		params.push_back(pushSymbol(line, ST::VariableDeclaration, DSLSymbol::VariableDeclaration{ paramNames[i], typeDecl }));
	}
	pushSymbol(line, ST::FunctionDeclaration, DSLSymbol::FunctionDeclaration{ name, params, returnType });

	m_pendingSelectTarget = seedStatementPlaceholder(insertLineAfter(line, line.scopeLevel + 1));
	if (returnType != DSLType::Void)
		m_pendingComposeReturnValue = true; // the seeded body line doubles as the enforced `return |` slot
}

// Re-applies the Declare-function flow to an existing header, keeping symbol identity. Parameters match by position:
// an unchanged type keeps its VariableDeclaration (renamed in place). A changed type or dropped tail is refused
// while anything would dangle.
void ScriptEditor::commitFunctionRedeclare()
{
	DSLCodeLine& line = *m_flowEditLine;
	DSLSymbol* funcSymbol = line.head();
	if (funcSymbol == nullptr || funcSymbol->type != ST::FunctionDeclaration)
	{
		cancelCompose();
		return;
	}
	DSLSymbol::FunctionDeclaration& f = oc::get<DSLSymbol::FunctionDeclaration>(funcSymbol->data);
	auto paramTypeOf = [](const DSLSymbol* param) -> DSLType
	{
		const DSLSymbol::VariableDeclaration& d = oc::get<DSLSymbol::VariableDeclaration>(param->data);
		return oc::get<DSLSymbol::TypeDeclaration>(d.typeSymbol->data).type;
	};

	// Guards run before any mutation; a refusal keeps the flow composing.
	const size_t oldCount = f.parameterVarDeclarations.size();
	bool signatureChanged = (oldCount != m_pendingParamTypes.size());
	for (size_t i = 0; !signatureChanged && i < oldCount; ++i)
		signatureChanged = (paramTypeOf(f.parameterVarDeclarations[i]) != m_pendingParamTypes[i]);
	if (signatureChanged && AutoCompleteRules::isFunctionReferenced(funcSymbol, m_document.file))
		return; // call sites are typed against the old list
	// Only a call that consumes the result is typed against the return type.
	if (m_pendingReturnType != f.returnType && AutoCompleteRules::isFunctionResultUsed(funcSymbol, m_document.file))
		return;
	for (size_t i = 0; i < oldCount; ++i)
	{
		const bool kept = i < m_pendingParamTypes.size() && paramTypeOf(f.parameterVarDeclarations[i]) == m_pendingParamTypes[i];
		if (!kept && AutoCompleteRules::isVariableReferenced(f.parameterVarDeclarations[i], m_document.file))
			return; // the body still uses a parameter this edit would remove/retype
	}

	const oc::string name = m_pendingFunctionName;
	const oc::vector<DSLType> paramTypes = m_pendingParamTypes;
	const oc::vector<oc::string> paramNames = m_pendingParamNames;
	const oc::vector<bool> paramRefs = m_pendingParamRefs;
	const DSLType returnType = m_pendingReturnType;
	cancelCompose();

	DSLSymbol* originalHead = line.head();
	oc::vector<DSLSymbol*> params;
	for (size_t i = 0; i < paramTypes.size(); ++i)
	{
		DSLSymbol* existing = (i < oldCount) ? f.parameterVarDeclarations[i] : nullptr;
		if (existing != nullptr && paramTypeOf(existing) == paramTypes[i])
		{
			DSLSymbol::VariableDeclaration& d = oc::get<DSLSymbol::VariableDeclaration>(existing->data);
			d.name = paramNames[i];
			d.isRef = paramRefs[i];
			params.push_back(existing);
		}
		else
		{
			DSLSymbol* typeDecl = pushSymbol(line, ST::TypeDeclaration, DSLSymbol::TypeDeclaration{ paramTypes[i] });
			params.push_back(pushSymbol(line, ST::VariableDeclaration,
				DSLSymbol::VariableDeclaration{ paramNames[i], typeDecl, nullptr, paramRefs[i] }));
		}
	}
	f.name = name;
	f.parameterVarDeclarations = params;
	const DSLType oldReturnType = f.returnType;
	f.returnType = returnType;

	restoreHeadAndCollect(line, originalHead);
	m_pendingSelectLineEnd = m_cursorLine;
	if (returnType != oldReturnType)
		applyFunctionReturnChange(funcSymbol, returnType);
}

DSLType ScriptEditor::currentCallParamType() const
{
	const CallStage& stage = m_callStack.back();
	const DSLSymbol::FunctionDeclaration& callee = oc::get<DSLSymbol::FunctionDeclaration>(stage.func->data);
	// Past the declared parameters (a variadic tail): Void means "any value", not a statement slot.
	if (stage.argChains.size() >= callee.parameterVarDeclarations.size())
		return DSLType::Void;
	const DSLSymbol::VariableDeclaration& param = oc::get<DSLSymbol::VariableDeclaration>(
		callee.parameterVarDeclarations[stage.argChains.size()]->data);
	return oc::get<DSLSymbol::TypeDeclaration>(param.typeSymbol->data).type;
}

// "name(param0 = <resolved>, param1 = " from the staged-call state. Positional builtins skip the "name = " labels.
oc::string ScriptEditor::callComposePrefix() const
{
	const CallStage& stage = m_callStack.back();
	const DSLSymbol::FunctionDeclaration& callee = oc::get<DSLSymbol::FunctionDeclaration>(stage.func->data);
	oc::string text = (stage.receiver != nullptr
		? oc::get<DSLSymbol::VariableDeclaration>(stage.receiver->data).name + "."
			+ (stage.receiverPath.empty() ? oc::string() : stage.receiverPath + ".")
		: oc::string())
		+ callee.name + "(";
	// A variadic tail has no declared cap, so every resolved argument shows.
	const size_t declaredCount = callee.parameterVarDeclarations.size();
	const size_t shownParams = callee.isVariadic
		? stage.argChains.size() + 1 : oc::min(stage.argChains.size() + 1, declaredCount);
	for (size_t i = 0; i < shownParams; ++i)
	{
		if (i > 0)
			text += ", ";
		// Variadic extras are positional (no declaration behind them), so they show as bare values.
		if (!callee.isPositionalCall && i < declaredCount)
		{
			const DSLSymbol::VariableDeclaration& param = oc::get<DSLSymbol::VariableDeclaration>(callee.parameterVarDeclarations[i]->data);
			if (param.isRef)
				text += "ref ";
			// Matches the committed call's rendering: "type name = ".
			text += oc::string(dslTypeName(oc::get<DSLSymbol::TypeDeclaration>(param.typeSymbol->data).type)) + " " + param.name + " = ";
		}
		if (i < stage.argChains.size())
			text += chainDisplayText(stage.argChains[i]);
	}
	return text;
}

// The current call stage's full lead-in: the context it was staged from (CallStage::outerLeadText) plus this call.
oc::string ScriptEditor::callStagePrefix() const
{
	return m_callStack.back().outerLeadText + callComposePrefix();
}

oc::string ScriptEditor::chainLeadTextFor(ComposeMode mode) const
{
	return exprBasePrefixFor(mode);
}

// Suspends the chain compose while the call's arguments stage. The new CallStage saves m_exprStack, which
// may be entered again from within CallArgValue (a nested call).
bool ScriptEditor::tryBeginValueCallStaging(bool requireTypedText)
{
	if (requireTypedText && m_pendingWord.empty())
		return false; // only over typed text: a stray '(' must never resolve off a default highlight
	const Candidate* picked = selectedCandidate();
	if (picked == nullptr || !isParameterizedFunction(*picked))
		return false;

	// Capture before the save/reset below.
	const oc::string outerLead = chainLeadTextFor(m_composeMode) + exprComposePrefixFromStack();

	CallStage& stage = m_callStack.emplace_back();
	stage.func = picked->refSymbol;
	stage.receiver = picked->receiver;
	stage.receiverPath = picked->receiverPath;
	stage.returnMode = m_composeMode;
	stage.outerLeadText = outerLead;
	stage.savedExprStack = oc::move(m_exprStack);
	stage.savedPendingGroup = oc::move(m_exprPendingGroup);
	stage.savedHasPendingGroup = m_exprHasPendingGroup;
	m_exprStack.assign(1, ExprFrame{});
	m_exprHasPendingGroup = false;

	enterCompose(ComposeMode::CallArgValue, callStagePrefix());
	return true;
}

// The value constraint of `mode`'s slot, as refreshCandidates applies it. Void + !outAnyValue = a statement context.
DSLType ScriptEditor::valueContextExpectedType(ComposeMode mode, bool& outAnyValue) const
{
	outAnyValue = false;
	const DSLType liveChainType = (!m_exprStack.empty() && !m_exprStack[0].terms.empty())
		? chainElementType(m_exprStack[0].terms) : DSLType::Void;
	switch (mode)
	{
	case ComposeMode::DeclareValue:
		return m_pendingDeclareType;
	case ComposeMode::ConditionLeft:
	case ComposeMode::ForConditionLeft:
		outAnyValue = liveChainType == DSLType::Void;
		return liveChainType;
	case ComposeMode::ConditionRight:
		return chainElementType(m_conditionLeftChain.terms);
	case ComposeMode::ForVarValue:
	case ComposeMode::ForIncrementValue:
		return m_forVarType;
	case ComposeMode::ForEachSource:
	case ComposeMode::IfExistSource:
		// MemberSelect filters by one type, so it offers everything; the stage's confirm checks.
		outAnyValue = true;
		return DSLType::Void;
	case ComposeMode::IfExistKey:
	{
		// The key's type is the CONTAINER's, so dotting toward one filters by exactly what the lookup takes.
		const BindingObject* container = ifExistContainer();
		return container != nullptr ? container->lookupKeyType : DSLType::Void;
	}
	case ComposeMode::ForConditionValue:
	{
		const DSLType boundType = chainElementType(m_forConditionLeftChain.terms);
		return boundType != DSLType::Void ? boundType : m_forVarType;
	}
	case ComposeMode::ReassignValue:
		return reassignTargetType();
	case ComposeMode::ReturnValue:
	{
		const SyntaxSpan* span = currentSpan(m_formatted, m_cursorLine, m_cursorSpan);
		return (span != nullptr && span->slot.line != nullptr)
			? AutoCompleteRules::enclosingFunctionReturnType(*span->slot.line, m_document.file) : DSLType::Void;
	}
	case ComposeMode::CallArgValue:
		return currentCallParamType();
	case ComposeMode::EditExpr:
		outAnyValue = m_editValueType == DSLType::Void;
		return m_editValueType;
	default:
		return DSLType::Void; // FilterCandidates: a statement slot
	}
}

// Re-applies a dotted member path onto a just-entered MemberSelect (the reverse of the '.'-extension steps).
void ScriptEditor::restoreMemberPath(const oc::string& dottedPath)
{
	size_t start = 0;
	while (start < dottedPath.size())
	{
		const size_t dot = dottedPath.find('.', start);
		const oc::string segment = dottedPath.substr(start, dot == oc::string::npos ? oc::string::npos : dot - start);
		m_memberPath.push_back(segment);
		m_memberReceiverType = resolveMemberType(m_memberReceiverType, segment);
		m_composePrefix += segment + ".";
		if (dot == oc::string::npos)
			break;
		start = dot + 1;
	}
}

void ScriptEditor::enterMemberSelect(DSLSymbol* receiverDecl)
{
	m_memberReceiver = receiverDecl;
	m_memberPath.clear();
	m_memberReceiverType = declaredTypeOf(receiverDecl);
	m_memberReturnMode = m_composeMode;
	m_memberExpectedType = valueContextExpectedType(m_composeMode, m_memberAnyValue);
	const oc::string& name = oc::get<DSLSymbol::VariableDeclaration>(receiverDecl->data).name;
	enterCompose(ComposeMode::MemberSelect, m_composePrefix + name + ".");
}

DSLSymbol* ScriptEditor::buildReceiverChain(DSLSymbol* rootDecl, const oc::string& dottedPath, DSLCodeLine& line)
{
	DSLSymbol* current = pushSymbol(line, ST::VariableReference, DSLSymbol::VariableReference{ rootDecl });
	DSLType currentType = declaredTypeOf(rootDecl);
	size_t start = 0;
	while (start < dottedPath.size())
	{
		const size_t dot = dottedPath.find('.', start);
		const oc::string name = dottedPath.substr(start, dot == oc::string::npos ? oc::string::npos : dot - start);
		const DSLType memberType = resolveMemberType(currentType, name);
		current = pushSymbol(line, ST::MemberAccess, DSLSymbol::MemberAccess{ current, name, memberType });
		currentType = memberType;
		if (dot == oc::string::npos)
			break;
		start = dot + 1;
	}
	return current;
}

// The staged arguments become CallArgument values: a picked candidate or a complete vector component list each.
DSLSymbol* ScriptEditor::buildCallFromStagedArgs(DSLSymbol* funcSymbol, DSLSymbol* receiverDecl, const oc::string& receiverPath,
	const oc::vector<PendingExprChain>& argChains, DSLCodeLine& line)
{
	const DSLSymbol::FunctionDeclaration& callee = oc::get<DSLSymbol::FunctionDeclaration>(funcSymbol->data);
	oc::vector<DSLSymbol::CallArgument> args;
	for (size_t i = 0; i < argChains.size(); ++i)
	{
		DSLSymbol* value = buildExpressionFromTerms(argChains[i].terms, argChains[i].ops, line);
		// Variadic extras have no declaration: they land as positional arguments (parameter nullptr).
		DSLSymbol* param = (callee.isPositionalCall || i >= callee.parameterVarDeclarations.size())
			? nullptr : callee.parameterVarDeclarations[i];
		args.push_back(DSLSymbol::CallArgument{ param, value });
	}
	DSLSymbol* receiverRef = (receiverDecl != nullptr) ? buildReceiverChain(receiverDecl, receiverPath, line) : nullptr;
	return pushSymbol(line, ST::FunctionCall, DSLSymbol::FunctionCall{ funcSymbol, receiverRef, args });
}

// The last argument's confirm. A call value pops this stage and returns its term to the suspended chain.
// A call statement commits its whole line in one shot.
void ScriptEditor::commitCallStatement()
{
	CallStage stage = oc::move(m_callStack.back());
	m_callStack.pop_back();

	if (stage.returnMode != ComposeMode::None)
	{
		const ComposeMode back = stage.returnMode;
		PendingExprTerm term;
		term.candidate = Candidate{ oc::get<DSLSymbol::FunctionDeclaration>(stage.func->data).name,
			Candidate::Kind::Function, stage.func };
		term.candidate.receiver = stage.receiver;
		term.candidate.receiverPath = stage.receiverPath;
		term.callArgs = oc::move(stage.argChains);

		// Resume the suspended chain with the resolved call as its pending term.
		m_exprStack = oc::move(stage.savedExprStack);
		m_exprPendingGroup = oc::move(stage.savedPendingGroup);
		m_exprHasPendingGroup = stage.savedHasPendingGroup;
		enterCompose(back, "");
		m_exprPendingGroup = oc::move(term);
		m_exprHasPendingGroup = true;
		m_candidates.clear();
		m_composePrefix = chainLeadTextFor(back) + exprComposePrefixFromStack();
		return;
	}

	// A call statement's symbols are referenced by nothing else, so the wholesale rebuild is safe for a re-edit too.
	DSLCodeLine* linePtr = (m_flowEditLine != nullptr) ? m_flowEditLine : currentLineHeadOrCancel();
	if (linePtr == nullptr)
		return;
	DSLCodeLine& line = *linePtr;
	DSLSymbol* func = stage.func;
	DSLSymbol* receiver = stage.receiver;
	const oc::string receiverPath = stage.receiverPath;
	const oc::vector<PendingExprChain> argChains = oc::move(stage.argChains);
	cancelCompose();

	line.symbols.clear();
	buildCallFromStagedArgs(func, receiver, receiverPath, argChains, line);
	m_pendingSelectLineEnd = m_cursorLine;
}

// "for <type> <name> = " -- everything up to (not including) the loop variable's own initial value.
oc::string ScriptEditor::forVarPrefix() const
{
	return "for " + oc::string(dslTypeName(m_forVarType)) + " " + m_forVarName + " = ";
}

// The TYPE stage's lead-in: the keyword plus this binding's own "ref " once picked.
oc::string ScriptEditor::forEachTypeStagePrefix() const
{
	return oc::string("foreach ") + (m_forEachRef ? "ref " : "");
}

oc::string ScriptEditor::ifExistTypeStagePrefix() const
{
	return oc::string("ifexist ") + (m_ifExistRef ? "ref " : "");
}

oc::string ScriptEditor::forEachPrefix() const
{
	return forEachTypeStagePrefix() + dslTypeName(m_forEachElementType) + " " + m_forEachElementName + " in ";
}

oc::string ScriptEditor::ifExistPrefix() const
{
	return "ifexist " + oc::string(m_ifExistRef ? "ref " : "") + dslTypeName(m_ifExistType) + " "
		+ m_ifExistName + " in ";
}

oc::string ScriptEditor::ifExistKeyPrefix() const
{
	return ifExistPrefix() + chainDisplayText(m_ifExistContainerChain) + " at ";
}

const BindingObject* ScriptEditor::ifExistContainer() const
{
	if (m_ifExistContainerChain.terms.empty())
		return nullptr;
	return m_bindings.objectFor(chainElementType(m_ifExistContainerChain.terms));
}

// The ifexist counterpart of commitForEachStatement, plus the optional `at` key.
void ScriptEditor::commitIfExistStatement(const PendingExprChain& key)
{
	DSLCodeLine* linePtr = (m_flowEditLine != nullptr) ? m_flowEditLine : currentLineHeadOrCancel();
	if (linePtr == nullptr)
		return;
	DSLCodeLine& line = *linePtr;
	DSLSymbol* existingBoundVar = m_flowEditLoopVar;
	const DSLType elementType = m_ifExistType;
	const oc::string elementName = m_ifExistName;
	const bool isRef = m_ifExistRef;
	const bool reAuthoring = m_flowEditLine != nullptr;
	const PendingExprChain container = m_ifExistContainerChain;
	const bool hasKey = !key.terms.empty();
	cancelCompose();

	if (existingBoundVar != nullptr)
	{
		rebuildBoundHeaderSource(line, existingBoundVar, elementName, isRef, container, &key);
		return;
	}

	line.symbols.clear();
	DSLSymbol* containerValue = buildExpressionFromTerms(container.terms, container.ops, line);
	DSLSymbol* keyValue = hasKey ? buildExpressionFromTerms(key.terms, key.ops, line) : nullptr;
	DSLSymbol* typeDecl = pushSymbol(line, ST::TypeDeclaration, DSLSymbol::TypeDeclaration{ elementType });
	DSLSymbol* boundVar = pushSymbol(line, ST::VariableDeclaration,
		DSLSymbol::VariableDeclaration{ elementName, typeDecl, nullptr, isRef });
	m_pendingSelectTarget = pushSymbol(line, ST::FlowControl,
		DSLSymbol::FlowControl{ DSLFlowControl::IfExist, containerValue, boundVar, keyValue });
	if (!reAuthoring)
		m_pendingSelectTarget = seedStatementPlaceholder(insertLineAfter(line, line.scopeLevel + 1));
}

// Re-edit of a foreach or ifexist header: only the name, the source and (ifexist) the key change. The bound
// declaration keeps its symbol identity, since body statements reference it, and its type stays fixed.
// Leftovers are swept by the reachability pass.
void ScriptEditor::rebuildBoundHeaderSource(DSLCodeLine& line, DSLSymbol* boundVar, const oc::string& boundName,
	bool boundIsRef, const PendingExprChain& source, const PendingExprChain* key)
{
	DSLSymbol* originalHead = line.head();
	if (originalHead == nullptr || originalHead->type != ST::FlowControl)
		return;
	oc::get<DSLSymbol::VariableDeclaration>(boundVar->data).name = boundName;
	oc::get<DSLSymbol::VariableDeclaration>(boundVar->data).isRef = boundIsRef;
	DSLSymbol* sourceValue = buildExpressionFromTerms(source.terms, source.ops, line);
	DSLSymbol* keyValue = (key != nullptr && !key->terms.empty())
		? buildExpressionFromTerms(key->terms, key->ops, line) : nullptr;
	DSLSymbol::FlowControl& fc = oc::get<DSLSymbol::FlowControl>(originalHead->data);
	fc.condition = sourceValue;
	fc.forCondition = keyValue;
	restoreHeadAndCollect(line, originalHead);
	selectExpressionTail(keyValue != nullptr ? keyValue : sourceValue);
}

bool ScriptEditor::sequenceYields(DSLType sequenceType, DSLType elementType) const
{
	if (elementType == DSLType::Void)
		return false;
	const BindingObject* object = m_bindings.objectFor(sequenceType);
	return object != nullptr && object->sequenceElementType == elementType;
}

// Commits `foreach type name in sequence` in one shot. The element declaration is built here, and the body
// gets a seeded blank line.
void ScriptEditor::commitForEachStatement(const PendingExprChain& sequence)
{
	DSLCodeLine* linePtr = (m_flowEditLine != nullptr) ? m_flowEditLine : currentLineHeadOrCancel();
	if (linePtr == nullptr)
		return;
	DSLCodeLine& line = *linePtr;
	DSLSymbol* existingElementVar = m_flowEditLoopVar;
	const DSLType elementType = m_forEachElementType;
	const oc::string elementName = m_forEachElementName;
	const bool elementIsRef = m_forEachRef;
	const bool reAuthoring = m_flowEditLine != nullptr;
	cancelCompose();

	if (existingElementVar != nullptr)
	{
		rebuildBoundHeaderSource(line, existingElementVar, elementName, elementIsRef, sequence);
		return;
	}

	line.symbols.clear();
	DSLSymbol* sequenceValue = buildExpressionFromTerms(sequence.terms, sequence.ops, line);
	DSLSymbol* typeDecl = pushSymbol(line, ST::TypeDeclaration, DSLSymbol::TypeDeclaration{ elementType });
	DSLSymbol* elementVar = pushSymbol(line, ST::VariableDeclaration,
		DSLSymbol::VariableDeclaration{ elementName, typeDecl, nullptr, elementIsRef });
	m_pendingSelectTarget = pushSymbol(line, ST::FlowControl,
		DSLSymbol::FlowControl{ DSLFlowControl::ForEach, sequenceValue, elementVar });
	if (!reAuthoring)
		m_pendingSelectTarget = seedStatementPlaceholder(insertLineAfter(line, line.scopeLevel + 1));
}

// forVarPrefix() plus the resolved initial value. Called only after ForVarValue has confirmed.
oc::string ScriptEditor::forVarDeclPrefix() const
{
	return forVarPrefix() + chainDisplayText(m_forVarInitChain);
}

// forVarDeclPrefix() plus the resolved condition clause.
oc::string ScriptEditor::forConditionPrefix() const
{
	return forVarDeclPrefix() + ", " + chainDisplayText(m_forConditionLeftChain) + " "
		+ m_forConditionOpCandidate.label + " " + chainDisplayText(m_forConditionValueChain);
}

// Commits a whole `for type name = init, name op bound, name incrOp step` in one shot, once every clause is in hand.
// Replaces the statement slot, then seeds the body one scope level deeper.
void ScriptEditor::commitForStatement()
{
	DSLCodeLine* linePtr = (m_flowEditLine != nullptr) ? m_flowEditLine : currentLineHeadOrCancel();
	if (linePtr == nullptr)
		return;
	DSLCodeLine& line = *linePtr;
	DSLSymbol* existingLoopVar = m_flowEditLoopVar;
	const DSLType varType = m_forVarType;
	const oc::string varName = m_forVarName;
	const PendingExprChain initChain = m_forVarInitChain;
	const PendingExprChain conditionLeftChain = m_forConditionLeftChain;
	const Candidate conditionOpCandidate = m_forConditionOpCandidate;
	const PendingExprChain conditionValueChain = m_forConditionValueChain;
	const Candidate incrementOpCandidate = m_forIncrementOpCandidate;
	const PendingExprChain incrementValueChain = m_forIncrementValueChain;
	cancelCompose();

	if (existingLoopVar != nullptr)
	{
		// Re-edit: the loop variable keeps its symbol identity (body statements reference it). The header is rebuilt
		// around it, and superseded parts are swept by the reachability pass.
		DSLSymbol* originalHead = line.head();
		m_forBuildLoopVar = existingLoopVar; // sentinel loop-var candidates in the chains resolve to it
		DSLSymbol::VariableDeclaration& decl = oc::get<DSLSymbol::VariableDeclaration>(existingLoopVar->data);
		decl.name = varName;
		decl.initialValue = resolveValueOrPlaceholder(varType, initChain.terms, initChain.ops, line);

		DSLSymbol* condLeft = buildExpressionFromTerms(conditionLeftChain.terms, conditionLeftChain.ops, line);
		DSLSymbol* condRight = buildExpressionFromTerms(conditionValueChain.terms, conditionValueChain.ops, line);
		DSLSymbol* condition = pushSymbol(line, ST::Expression, DSLSymbol::Expression{ { condLeft, condRight }, { conditionOpCandidate.op } });
		DSLSymbol* incrLeft = pushSymbol(line, ST::VariableReference, DSLSymbol::VariableReference{ existingLoopVar });
		DSLSymbol* incrRight = buildExpressionFromTerms(incrementValueChain.terms, incrementValueChain.ops, line);
		DSLSymbol* increment = pushSymbol(line, ST::Expression, DSLSymbol::Expression{ { incrLeft, incrRight }, { incrementOpCandidate.op } });
		m_forBuildLoopVar = nullptr;

		DSLSymbol::FlowControl& fc = oc::get<DSLSymbol::FlowControl>(originalHead->data);
		fc.forCondition = condition;
		fc.forIncrement = increment;

		restoreHeadAndCollect(line, originalHead);
		selectExpressionTail(increment);
		return;
	}

	line.symbols.clear();

	// Built first: the sentinel loop-var candidates in the condition and increment chains resolve to it.
	DSLSymbol* typeDecl = pushSymbol(line, ST::TypeDeclaration, DSLSymbol::TypeDeclaration{ varType });
	DSLSymbol* initValue = resolveValueOrPlaceholder(varType, initChain.terms, initChain.ops, line);
	DSLSymbol* loopVar = pushSymbol(line, ST::VariableDeclaration, DSLSymbol::VariableDeclaration{ varName, typeDecl, initValue });
	m_forBuildLoopVar = loopVar;

	DSLSymbol* condLeft = buildExpressionFromTerms(conditionLeftChain.terms, conditionLeftChain.ops, line);
	DSLSymbol* condRight = buildExpressionFromTerms(conditionValueChain.terms, conditionValueChain.ops, line);
	DSLSymbol* condition = pushSymbol(line, ST::Expression, DSLSymbol::Expression{ { condLeft, condRight }, { conditionOpCandidate.op } });

	DSLSymbol* incrLeft = pushSymbol(line, ST::VariableReference, DSLSymbol::VariableReference{ loopVar });
	DSLSymbol* incrRight = buildExpressionFromTerms(incrementValueChain.terms, incrementValueChain.ops, line);
	DSLSymbol* increment = pushSymbol(line, ST::Expression, DSLSymbol::Expression{ { incrLeft, incrRight }, { incrementOpCandidate.op } });
	m_forBuildLoopVar = nullptr;

	pushSymbol(line, ST::FlowControl, DSLSymbol::FlowControl{ DSLFlowControl::For, nullptr, loopVar, condition, increment });

	m_pendingSelectTarget = seedStatementPlaceholder(insertLineAfter(line, line.scopeLevel + 1));
}

// Replaces the selected STATEMENT line wholesale with `candidate`. Never inserts lines (Enter does that).
void ScriptEditor::applyCandidate(const Candidate& candidate)
{
	const SyntaxSpan* span = currentSpan(m_formatted, m_cursorLine, m_cursorSpan);
	if (span == nullptr || span->slot.kind != SlotRef::Kind::LineHead || span->slot.line == nullptr)
		return;
	DSLCodeLine& line = *span->slot.line;
	line.symbols.clear();

	DSLSymbol* newHead = nullptr;

	// KeywordIf, KeywordWhile and DeclareType never reach this switch: confirmCompose handles them first.
	switch (candidate.kind)
	{
	case Candidate::Kind::KeywordReturn:
	{
		const DSLType retType = AutoCompleteRules::enclosingFunctionReturnType(line, m_document.file);
		DSLSymbol* value = (retType == DSLType::Void) ? nullptr : pushSymbol(line, ST::Placeholder, DSLSymbol::Placeholder{ retType });
		newHead = pushSymbol(line, ST::FlowControl, DSLSymbol::FlowControl{ DSLFlowControl::Return, value });
		break;
	}
	case Candidate::Kind::KeywordBreak:
		newHead = pushSymbol(line, ST::FlowControl, DSLSymbol::FlowControl{ DSLFlowControl::Break, nullptr });
		break;
	case Candidate::Kind::DeclareType:
		break; // handled earlier in confirmCompose
	default:
		newHead = buildValueFromCandidate(candidate, line);
		break;
	}

	if (newHead != nullptr)
		m_pendingSelectTarget = newHead;
}

// ---- In-place expression editing (EditExpr / ReplaceOperator) ----

namespace
{
	// Every symbol reachable from `symbol` through the cross-reference fields. Linear lookup: a line owns a few dozen symbols.
	void markReachable(const DSLSymbol* symbol, oc::vector<const DSLSymbol*>& reachable)
	{
		if (symbol == nullptr || oc::find(reachable.begin(), reachable.end(), symbol) != reachable.end())
			return;
		reachable.push_back(symbol);
		switch (symbol->type)
		{
		case ST::VariableReference:
			markReachable(oc::get<DSLSymbol::VariableReference>(symbol->data).declaration, reachable);
			break;
		case ST::VariableDeclaration:
		{
			const DSLSymbol::VariableDeclaration& v = oc::get<DSLSymbol::VariableDeclaration>(symbol->data);
			markReachable(v.typeSymbol, reachable);
			markReachable(v.initialValue, reachable);
			break;
		}
		case ST::FunctionCall:
		{
			const DSLSymbol::FunctionCall& call = oc::get<DSLSymbol::FunctionCall>(symbol->data);
			markReachable(call.functionSymbol, reachable);
			markReachable(call.receiver, reachable);
			for (const DSLSymbol::CallArgument& arg : call.arguments)
			{
				markReachable(arg.parameter, reachable);
				markReachable(arg.value, reachable);
			}
			break;
		}
		case ST::FunctionDeclaration:
			for (DSLSymbol* param : oc::get<DSLSymbol::FunctionDeclaration>(symbol->data).parameterVarDeclarations)
				markReachable(param, reachable);
			break;
		case ST::FlowControl:
		{
			const DSLSymbol::FlowControl& fc = oc::get<DSLSymbol::FlowControl>(symbol->data);
			markReachable(fc.condition, reachable);
			markReachable(fc.forLoopVar, reachable);
			markReachable(fc.forCondition, reachable);
			markReachable(fc.forIncrement, reachable);
			break;
		}
		case ST::Expression:
			for (DSLSymbol* operand : oc::get<DSLSymbol::Expression>(symbol->data).operands)
				markReachable(operand, reachable);
			break;
		case ST::MemberAccess:
			markReachable(oc::get<DSLSymbol::MemberAccess>(symbol->data).receiver, reachable);
			break;
		default:
			break; // Constant/TypeDeclaration/Placeholder hold no cross-references
		}
	}
}

namespace
{
	bool chainFromSymbol(const DSLSymbol* symbol, PendingExprChain& out); // defined below; mutually recursive with termFromSymbol

	// Walks a receiver (a VariableReference or a MemberAccess chain over one) to its ROOT declaration and dotted path.
	// False = any other shape.
	bool receiverChainToRoot(const DSLSymbol* symbol, DSLSymbol*& outRootDecl, oc::string& outPath)
	{
		oc::string path;
		const DSLSymbol* current = symbol;
		while (current != nullptr && current->type == ST::MemberAccess)
		{
			const DSLSymbol::MemberAccess& m = oc::get<DSLSymbol::MemberAccess>(current->data);
			path = m.memberName + (path.empty() ? "" : "." + path);
			current = m.receiver;
		}
		if (current == nullptr || current->type != ST::VariableReference)
			return false;
		outRootDecl = oc::get<DSLSymbol::VariableReference>(current->data).declaration;
		outPath = oc::move(path);
		return outRootDecl != nullptr;
	}

	// The reverse of buildExpressionTerm: a committed value back into compose form, so a group can reopen (beginReopenGroup).
	// False = not round-trippable. A restore never approximates.
	bool termFromSymbol(const DSLSymbol* symbol, PendingExprTerm& out)
	{
		switch (symbol->type)
		{
		case ST::Constant:
		{
			const DSLSymbol::Constant& c = oc::get<DSLSymbol::Constant>(symbol->data);
			const oc::string label = (c.type == DSLType::String) ? "\"" + c.value + "\"" : c.value;
			out = PendingExprTerm{ false, Candidate{ label, Candidate::Kind::Literal, nullptr, c.type }, {}, {} };
			return true;
		}
		case ST::VariableReference:
		{
			const DSLSymbol::VariableReference& r = oc::get<DSLSymbol::VariableReference>(symbol->data);
			if (r.declaration == nullptr)
				return false;
			out = PendingExprTerm{ false,
				Candidate{ oc::get<DSLSymbol::VariableDeclaration>(r.declaration->data).name, Candidate::Kind::Variable, r.declaration }, {}, {} };
			return true;
		}
		case ST::MemberAccess:
		{
			DSLSymbol* rootDecl = nullptr;
			oc::string path;
			if (!receiverChainToRoot(symbol, rootDecl, path))
				return false;
			out = PendingExprTerm{ false, Candidate{ path, Candidate::Kind::Member, rootDecl,
				oc::get<DSLSymbol::MemberAccess>(symbol->data).type }, {}, {} };
			return true;
		}
		case ST::FunctionCall:
		{
			const DSLSymbol::FunctionCall& call = oc::get<DSLSymbol::FunctionCall>(symbol->data);
			if (call.functionSymbol == nullptr)
				return false;
			DSLSymbol* receiverDecl = nullptr;
			oc::string receiverPath;
			if (call.receiver != nullptr)
			{
				oc::string fullPath;
				if (!receiverChainToRoot(call.receiver, receiverDecl, fullPath))
					return false;
				receiverPath = oc::move(fullPath); // "" for a direct dot-call (receiver = the root reference)
			}
			const DSLSymbol::FunctionDeclaration& callee = oc::get<DSLSymbol::FunctionDeclaration>(call.functionSymbol->data);
			PendingExprTerm term{ false, Candidate{ callee.name, Candidate::Kind::Function, call.functionSymbol }, {}, {} };
			term.candidate.receiver = receiverDecl;
			term.candidate.receiverPath = oc::move(receiverPath);
			if (!call.arguments.empty())
			{
				if (callee.isVariadic ? call.arguments.size() < callee.parameterVarDeclarations.size()
					: call.arguments.size() != callee.parameterVarDeclarations.size())
					return false; // arity doesn't line up with the declaration -- nothing sane to re-stage against
				for (const DSLSymbol::CallArgument& arg : call.arguments)
				{
					PendingExprChain argChain;
					if (!chainFromSymbol(arg.value, argChain))
						return false; // not restorable (a placeholder, ...) -- refuse, never approximate
					term.callArgs.push_back(oc::move(argChain));
				}
			}
			out = oc::move(term);
			return true;
		}
		case ST::Expression:
		{
			// A nested chain re-composes as a group: inside an arithmetic chain only the parens tell them apart.
			const DSLSymbol::Expression& e = oc::get<DSLSymbol::Expression>(symbol->data);
			PendingExprTerm group{ true, {}, {}, {} };
			for (const DSLSymbol* operand : e.operands)
			{
				PendingExprTerm term;
				if (!termFromSymbol(operand, term))
					return false;
				group.groupTerms.push_back(oc::move(term));
			}
			group.groupOps = e.operators;
			out = oc::move(group);
			return true;
		}
		default:
			return false;
		}
	}

	// A committed value back into a staged CHAIN: a flat (ungrouped) arithmetic Expression becomes its terms
	// and operators; anything else round-trips as a single term. False = not restorable (see termFromSymbol).
	bool chainFromSymbol(const DSLSymbol* symbol, PendingExprChain& out)
	{
		if (symbol != nullptr && symbol->type == ST::Expression)
		{
			const DSLSymbol::Expression& e = oc::get<DSLSymbol::Expression>(symbol->data);
			if (!e.grouped && !e.operators.empty() && dslIsArithmeticOperator(e.operators[0]))
			{
				out.terms.clear();
				for (const DSLSymbol* operand : e.operands)
				{
					PendingExprTerm term;
					if (!termFromSymbol(operand, term))
						return false;
					out.terms.push_back(oc::move(term));
				}
				out.ops = e.operators;
				return true;
			}
		}
		PendingExprTerm term;
		if (!termFromSymbol(symbol, term))
			return false;
		out.terms.assign(1, oc::move(term));
		out.ops.clear();
		return true;
	}

}

// Restores the head as the last symbol, then sweeps symbols no longer reachable from it. Tail of every in-place edit.
void ScriptEditor::restoreHeadAndCollect(DSLCodeLine& line, DSLSymbol* originalHead)
{
	if (originalHead != nullptr && line.head() != originalHead)
	{
		auto it = oc::find_if(line.symbols.begin(), line.symbols.end(),
			[&](const oc::unique_ptr<DSLSymbol>& s) { return s.get() == originalHead; });
		if (it != line.symbols.end())
		{
			oc::unique_ptr<DSLSymbol> moved = oc::move(*it);
			line.symbols.erase(it);
			line.symbols.push_back(oc::move(moved));
		}
	}

	oc::vector<const DSLSymbol*> reachable;
	markReachable(line.head(), reachable);
	oc::erase_if(line.symbols, [&](const oc::unique_ptr<DSLSymbol>& s)
		{ return oc::find(reachable.begin(), reachable.end(), s.get()) == reachable.end(); });
}

// LineHead never comes through here (applyCandidate rebuilds the line instead).
void ScriptEditor::writeSlot(const SlotRef& slot, DSLSymbol* newSymbol)
{
	switch (slot.kind)
	{
	case SlotRef::Kind::FlowControlCondition:
		oc::get<DSLSymbol::FlowControl>(slot.parent->data).condition = newSymbol;
		break;
	case SlotRef::Kind::CallArgumentValue:
		oc::get<DSLSymbol::FunctionCall>(slot.parent->data).arguments[slot.argIndex].value = newSymbol;
		break;
	case SlotRef::Kind::VariableDeclarationInitialValue:
		oc::get<DSLSymbol::VariableDeclaration>(slot.parent->data).initialValue = newSymbol;
		break;
	case SlotRef::Kind::ExpressionOperand:
		oc::get<DSLSymbol::Expression>(slot.parent->data).operands[slot.argIndex] = newSymbol;
		break;
	default:
		break;
	}
}

// Repoints every value-position field in `line` from oldSymbol to newSymbol. A flat walk: values are only referenced within their line.
void ScriptEditor::repointSymbol(DSLCodeLine& line, DSLSymbol* oldSymbol, DSLSymbol* newSymbol)
{
	auto fix = [&](DSLSymbol*& field) { if (field == oldSymbol) field = newSymbol; };
	for (const oc::unique_ptr<DSLSymbol>& s : line.symbols)
	{
		switch (s->type)
		{
		case ST::VariableDeclaration:
			fix(oc::get<DSLSymbol::VariableDeclaration>(s->data).initialValue);
			break;
		case ST::FunctionCall:
		{
			DSLSymbol::FunctionCall& call = oc::get<DSLSymbol::FunctionCall>(s->data);
			fix(call.receiver);
			for (DSLSymbol::CallArgument& arg : call.arguments)
				fix(arg.value);
			break;
		}
		case ST::FlowControl:
		{
			DSLSymbol::FlowControl& fc = oc::get<DSLSymbol::FlowControl>(s->data);
			fix(fc.condition);
			fix(fc.forCondition);
			fix(fc.forIncrement);
			break;
		}
		case ST::Expression:
			for (DSLSymbol*& operand : oc::get<DSLSymbol::Expression>(s->data).operands)
				fix(operand);
			break;
		case ST::MemberAccess:
			fix(oc::get<DSLSymbol::MemberAccess>(s->data).receiver);
			break;
		default:
			break;
		}
	}
}

// Selects the END of a value: a group's ')' span, or the last operand of a chain.
void ScriptEditor::selectExpressionTail(DSLSymbol* value)
{
	DSLSymbol* target = value;
	bool groupClose = false;
	while (target != nullptr && target->type == ST::Expression)
	{
		const DSLSymbol::Expression& e = oc::get<DSLSymbol::Expression>(target->data);
		if (e.grouped)
		{
			groupClose = true;
			break;
		}
		target = e.operands.back();
	}
	m_pendingSelectTarget = target;
	m_pendingSelectGroupClose = groupClose;
}

// Shared tail of both chain deletions. A chain left with one operand unwraps: its holders repoint to the survivor.
void ScriptEditor::finishChainShrink(DSLSymbol* exprSymbol, DSLSymbol* originalHead, int selectOperand)
{
	DSLCodeLine& line = *exprSymbol->line;
	DSLSymbol::Expression& e = oc::get<DSLSymbol::Expression>(exprSymbol->data);
	DSLSymbol* select = e.operands[oc::clamp(selectOperand, 0, static_cast<int>(e.operands.size()) - 1)];
	if (e.operands.size() == 1)
		repointSymbol(line, exprSymbol, e.operands[0]);
	restoreHeadAndCollect(line, originalHead);
	selectExpressionTail(select);
}

// Backspace on a chain operand: removes it with its adjacent operator. Arithmetic only.
void ScriptEditor::deleteChainOperand(DSLSymbol* exprSymbol, int operandIndex)
{
	DSLSymbol::Expression& e = oc::get<DSLSymbol::Expression>(exprSymbol->data);
	const int opIndex = (operandIndex > 0) ? operandIndex - 1 : 0;
	if (opIndex >= static_cast<int>(e.operators.size()) || !dslIsChainOperator(e.operators[opIndex]))
		return;
	DSLSymbol* originalHead = exprSymbol->line->head();
	e.operands.erase(e.operands.begin() + operandIndex);
	e.operators.erase(e.operators.begin() + opIndex);
	finishChainShrink(exprSymbol, originalHead, operandIndex);
}

// Backspace on a chain operator's span: removes it with the operand after it.
void ScriptEditor::deleteChainOperator(DSLSymbol* exprSymbol, int operatorIndex)
{
	DSLSymbol::Expression& e = oc::get<DSLSymbol::Expression>(exprSymbol->data);
	if (operatorIndex >= static_cast<int>(e.operators.size()) || !dslIsChainOperator(e.operators[operatorIndex]))
		return;
	DSLSymbol* originalHead = exprSymbol->line->head();
	e.operands.erase(e.operands.begin() + operatorIndex + 1);
	e.operators.erase(e.operators.begin() + operatorIndex);
	finishChainShrink(exprSymbol, originalHead, operatorIndex);
}

// Typing over a selected value or chain operand starts an in-place replace.
void ScriptEditor::beginEditExprReplace(const SyntaxSpan& span)
{
	m_editSlot = span.slot;
	m_editChainExpr = (span.slot.kind == SlotRef::Kind::ExpressionOperand) ? span.slot.parent : nullptr;
	m_editOperandIndex = (span.slot.kind == SlotRef::Kind::ExpressionOperand) ? span.slot.argIndex : 0;
	m_editInsert = false;
	m_editAnchorSymbol = span.symbol;
	m_editAnchorText.clear();
	m_editValueType = AutoCompleteRules::expectedTypeForSlot(span.slot, m_document.file);
	enterChainStage(ComposeMode::EditExpr);
}

// An arithmetic operator typed over a selected value chains the new segment after it. Splices into an arithmetic parent
// chain; otherwise wraps the anchor in a new nested chain, so structural Expressions stay binary.
void ScriptEditor::beginEditExprInsert(const SyntaxSpan& span, DSLOperator leadOp, const oc::string& anchorText)
{
	m_editSlot = span.slot;
	m_editChainExpr = nullptr;
	m_editOperandIndex = 0;
	if (span.slot.kind == SlotRef::Kind::ExpressionOperand)
	{
		const DSLSymbol::Expression& e = oc::get<DSLSymbol::Expression>(span.slot.parent->data);
		// A one-operand group ("(a)") has no operators and splices the same way: the chain grows inside the parens.
		if (e.operators.empty() || dslIsArithmeticOperator(e.operators[0]))
		{
			m_editChainExpr = span.slot.parent;
			m_editOperandIndex = span.slot.argIndex;
		}
	}
	m_editInsert = true;
	m_editLeadOp = leadOp;
	m_editAnchorSymbol = span.symbol;
	m_editAnchorText = anchorText;
	m_editValueType = AutoCompleteRules::expectedTypeForSlot(span.slot, m_document.file);
	enterChainStage(ComposeMode::EditExpr);
}

// Backspace on a committed group's ')' reopens it for editing. False when the group does not round-trip.
bool ScriptEditor::beginReopenGroup(const SyntaxSpan& span)
{
	PendingExprTerm groupTerm;
	if (!termFromSymbol(span.symbol, groupTerm) || !groupTerm.isGroup || groupTerm.groupTerms.empty())
		return false;

	m_editSlot = span.slot;
	m_editChainExpr = (span.slot.kind == SlotRef::Kind::ExpressionOperand) ? span.slot.parent : nullptr;
	m_editOperandIndex = (span.slot.kind == SlotRef::Kind::ExpressionOperand) ? span.slot.argIndex : 0;
	m_editInsert = false;
	m_editAnchorSymbol = span.symbol;
	m_editAnchorText.clear();
	m_editValueType = AutoCompleteRules::expectedTypeForSlot(span.slot, m_document.file);

	// The stack is the state just before the group's ')' was typed. Confirming waits until the group is re-closed.
	ExprFrame reopened{ oc::move(groupTerm.groupTerms), oc::move(groupTerm.groupOps) };
	PendingExprTerm lastTerm = oc::move(reopened.terms.back());
	reopened.terms.pop_back();
	m_exprStack.assign(1, ExprFrame{});
	m_exprStack.push_back(oc::move(reopened));
	m_exprHasPendingGroup = false;

	enterCompose(ComposeMode::EditExpr, "");
	if (lastTerm.isGroup)
	{
		m_exprPendingGroup = oc::move(lastTerm);
		m_exprHasPendingGroup = true;
	}
	else
	{
		m_pendingWord = lastTerm.candidate.label;
	}
	m_composePrefix = exprBasePrefix() + exprComposePrefixFromStack();
	refreshCandidates();
	computeComposeCover(span);
	return true;
}

// The compose box covers the group's whole "(...)" render, so its text does not show doubled. Columns stay stable while composing.
void ScriptEditor::computeComposeCover(const SyntaxSpan& groupCloseSpan)
{
	// The group's render starts N unspanned '(' characters before its leftmost inner span, where N is the
	// grouped-nesting depth down the first-operand chain ("((a + b) + c)" opens with two).
	int leadingParens = 0;
	const DSLSymbol* leftmost = groupCloseSpan.symbol;
	while (leftmost->type == ST::Expression)
	{
		const DSLSymbol::Expression& e = oc::get<DSLSymbol::Expression>(leftmost->data);
		if (e.grouped)
			++leadingParens;
		leftmost = e.operands.front();
	}

	m_composeCoverStart = oc::max(0, groupCloseSpan.startCol - 1);
	if (m_cursorLine >= 0 && m_cursorLine < static_cast<int>(m_formatted.size()))
		for (const SyntaxSpan& s : m_formatted[m_cursorLine].spans)
			if (s.symbol == leftmost)
			{
				m_composeCoverStart = oc::max(0, s.startCol - leadingParens);
				break;
			}
	m_composeCoverEnd = groupCloseSpan.endCol;
}

// Backspace on a flow-control header value re-opens the staged flow that authored it.
bool ScriptEditor::tryWidenFlowHeaderEdit()
{
	DSLCodeLine* line = (m_editChainExpr != nullptr) ? m_editChainExpr->line
		: (m_editSlot.parent != nullptr) ? m_editSlot.parent->line : nullptr;
	if (line == nullptr || line->head() == nullptr || line->head()->type != ST::FlowControl)
		return false;
	DSLSymbol* head = line->head();
	const DSLSymbol::FlowControl& fc = oc::get<DSLSymbol::FlowControl>(head->data);

	if (fc.control == DSLFlowControl::Return)
	{
		if (m_editChainExpr != nullptr || m_editSlot.kind != SlotRef::Kind::FlowControlCondition || m_editSlot.parent != head)
			return false;
		m_flowEditLine = line;
		enterChainStage(ComposeMode::ReturnValue);
		return true;
	}

	if (fc.control == DSLFlowControl::If || fc.control == DSLFlowControl::ElseIf || fc.control == DSLFlowControl::While)
	{
		// A comparison reopens at the matching stage: the RIGHT operand keeps the left side in the prefix.
		m_logicalTerms.clear();
		m_logicalOps.clear();
		if (m_editChainExpr == nullptr)
		{
			if (m_editSlot.kind != SlotRef::Kind::FlowControlCondition || m_editSlot.parent != head)
				return false;
			m_conditionControl = fc.control;
			m_flowEditLine = line;
			enterChainStage(ComposeMode::ConditionLeft);
			return true;
		}
		if (fc.condition != m_editChainExpr)
			return false;
		const DSLSymbol::Expression& cmp = oc::get<DSLSymbol::Expression>(m_editChainExpr->data);
		if (cmp.operands.size() != 2 || cmp.operators.size() != 1 || !dslIsComparisonOperator(cmp.operators[0]))
			return false;
		m_conditionControl = fc.control;
		if (m_editOperandIndex == 0)
		{
			m_flowEditLine = line;
			enterChainStage(ComposeMode::ConditionLeft);
			return true;
		}
		PendingExprChain left;
		if (!chainFromSymbol(cmp.operands[0], left))
			return false;
		m_conditionLeftChain = left;
		m_conditionOp = cmp.operators[0];
		m_flowEditLine = line;
		enterChainStage(ComposeMode::ConditionRight);
		return true;
	}

	if (fc.control == DSLFlowControl::ForEach || fc.control == DSLFlowControl::IfExist)
	{
		// The bound declaration has no value slot; the spans that widen are the SOURCE and, for ifexist, the KEY.
		// The bound declaration is kept on commit (m_flowEditLoopVar).
		const bool onKey = m_editSlot.kind == SlotRef::Kind::IfExistKey;
		if (m_editChainExpr != nullptr || fc.forLoopVar == nullptr || m_editSlot.parent != head
			|| (!onKey && m_editSlot.kind != SlotRef::Kind::FlowControlCondition))
			return false;
		const DSLSymbol::VariableDeclaration& boundDecl = oc::get<DSLSymbol::VariableDeclaration>(fc.forLoopVar->data);
		const DSLType boundType = oc::get<DSLSymbol::TypeDeclaration>(boundDecl.typeSymbol->data).type;
		if (fc.control == DSLFlowControl::IfExist)
		{
			// The container must round-trip first: the key candidates are typed off it.
			PendingExprChain container;
			if (!chainFromSymbol(fc.condition, container))
				return false;
			m_ifExistType = boundType;
			m_ifExistName = boundDecl.name;
			m_ifExistRef = boundDecl.isRef;
			m_ifExistContainerChain = container;
			m_flowEditLine = line;
			m_flowEditLoopVar = fc.forLoopVar;
			enterChainStage(onKey ? ComposeMode::IfExistKey : ComposeMode::IfExistSource);
			return true;
		}
		if (onKey)
			return false;
		m_flowEditLine = line;
		m_flowEditLoopVar = fc.forLoopVar;
		m_forEachElementType = boundType;
		m_forEachElementName = boundDecl.name;
		m_forEachRef = boundDecl.isRef;
		enterChainStage(ComposeMode::ForEachSource);
		return true;
	}

	if (fc.control != DSLFlowControl::For)
		return false;

	// A for-loop restores its whole staged state from the committed clauses first. A part that cannot round-trip refuses the widen.
	if (fc.forLoopVar == nullptr || fc.forCondition == nullptr || fc.forIncrement == nullptr
		|| fc.forCondition->type != ST::Expression || fc.forIncrement->type != ST::Expression)
		return false;
	const DSLSymbol::VariableDeclaration& loopDecl = oc::get<DSLSymbol::VariableDeclaration>(fc.forLoopVar->data);
	const DSLType varType = oc::get<DSLSymbol::TypeDeclaration>(loopDecl.typeSymbol->data).type;
	const DSLSymbol::Expression& cond = oc::get<DSLSymbol::Expression>(fc.forCondition->data);
	const DSLSymbol::Expression& incr = oc::get<DSLSymbol::Expression>(fc.forIncrement->data);
	if (cond.operands.size() != 2 || cond.operators.size() != 1 || !dslIsComparisonOperator(cond.operators[0])
		|| incr.operands.size() != 2 || incr.operators.size() != 1 || !dslIsAssignOperator(incr.operators[0]))
		return false;

	PendingExprChain initChain;
	if (!chainFromSymbol(loopDecl.initialValue, initChain))
		return false;
	PendingExprChain conditionLeft, conditionValue, incrementValue;
	if (!chainFromSymbol(cond.operands[0], conditionLeft)
		|| !chainFromSymbol(cond.operands[1], conditionValue)
		|| !chainFromSymbol(incr.operands[1], incrementValue))
		return false;

	ComposeMode target;
	if (m_editChainExpr == nullptr)
	{
		if (m_editSlot.kind != SlotRef::Kind::VariableDeclarationInitialValue || m_editSlot.parent != fc.forLoopVar)
			return false;
		target = ComposeMode::ForVarValue;
	}
	else if (m_editChainExpr == fc.forCondition)
		target = (m_editOperandIndex == 0) ? ComposeMode::ForConditionLeft : ComposeMode::ForConditionValue;
	else if (m_editChainExpr == fc.forIncrement)
		target = ComposeMode::ForIncrementValue;
	else
		return false;

	m_forVarType = varType;
	m_forVarName = loopDecl.name;
	m_forVarInitChain = initChain;
	m_forConditionLeftChain = conditionLeft;
	m_forConditionOpCandidate = Candidate{ dslOperatorText(cond.operators[0]), Candidate::Kind::Comparator, nullptr, DSLType::Void, cond.operators[0] };
	m_forConditionValueChain = conditionValue;
	m_forIncrementOpCandidate = Candidate{ dslOperatorText(incr.operators[0]), Candidate::Kind::AssignOperator, nullptr, DSLType::Void, incr.operators[0] };
	m_forIncrementValueChain = incrementValue;
	m_flowEditLine = line;
	m_flowEditLoopVar = fc.forLoopVar;

	// The widened-to stage starts empty; everything else shows in the prefix.
	enterChainStage(target);
	return true;
}

// Re-opens the staged Declare-function flow over an existing header.
void ScriptEditor::beginWidenFunctionHeader(DSLSymbol* funcSymbol)
{
	const DSLSymbol::FunctionDeclaration& f = oc::get<DSLSymbol::FunctionDeclaration>(funcSymbol->data);
	m_pendingFunctionName = f.name;
	m_pendingReturnType = f.returnType;
	m_pendingParamTypes.clear();
	m_pendingParamNames.clear();
	m_pendingParamRefs.clear();
	for (DSLSymbol* param : f.parameterVarDeclarations)
	{
		const DSLSymbol::VariableDeclaration& d = oc::get<DSLSymbol::VariableDeclaration>(param->data);
		m_pendingParamTypes.push_back(oc::get<DSLSymbol::TypeDeclaration>(d.typeSymbol->data).type);
		m_pendingParamNames.push_back(d.name);
		m_pendingParamRefs.push_back(d.isRef);
	}
	m_flowEditLine = funcSymbol->line;

	if (m_pendingParamNames.empty())
	{
		enterCompose(ComposeMode::FunctionDeclareName, "function ", m_pendingFunctionName);
		return;
	}
	// Pops the last parameter back into the compose box.
	m_pendingParamType = m_pendingParamTypes.back();
	m_pendingParamRef = m_pendingParamRefs.back();
	const oc::string lastName = m_pendingParamNames.back();
	m_pendingParamTypes.pop_back();
	m_pendingParamNames.pop_back();
	m_pendingParamRefs.pop_back();
	enterCompose(ComposeMode::FunctionParamName, currentParamPrefix(), lastName);
}

// Call-statement counterpart of tryWidenFlowHeaderEdit.
bool ScriptEditor::tryWidenCallStatementEdit()
{
	if (m_editChainExpr != nullptr || m_editSlot.kind != SlotRef::Kind::CallArgumentValue || m_editSlot.parent == nullptr)
		return false;
	DSLSymbol* callSymbol = m_editSlot.parent;
	if (callSymbol->line == nullptr || callSymbol->line->head() != callSymbol)
		return false;
	const DSLSymbol::FunctionCall& call = oc::get<DSLSymbol::FunctionCall>(callSymbol->data);
	if (call.functionSymbol == nullptr)
		return false;
	DSLSymbol* receiverDecl = nullptr;
	oc::string receiverPath;
	if (call.receiver != nullptr && !receiverChainToRoot(call.receiver, receiverDecl, receiverPath))
		return false;
	const DSLSymbol::FunctionDeclaration& callee = oc::get<DSLSymbol::FunctionDeclaration>(call.functionSymbol->data);
	const int argIndex = m_editSlot.argIndex;
	if (argIndex < 0 || argIndex >= static_cast<int>(call.arguments.size())
		|| (callee.isVariadic ? call.arguments.size() < callee.parameterVarDeclarations.size()
			: call.arguments.size() != callee.parameterVarDeclarations.size()))
		return false;

	// Arguments before the edited one restore as resolved chains; the edited one and those after re-author forward.
	oc::vector<PendingExprChain> argChains;
	for (int i = 0; i < argIndex; ++i)
	{
		PendingExprChain chain;
		if (!chainFromSymbol(call.arguments[i].value, chain))
			return false;
		argChains.push_back(oc::move(chain));
	}

	m_callStack.clear(); // safe: EditExpr (the only caller) never has a call already staging
	CallStage& stage = m_callStack.emplace_back();
	stage.func = call.functionSymbol;
	stage.receiver = receiverDecl;
	stage.receiverPath = oc::move(receiverPath);
	stage.argChains = oc::move(argChains);
	stage.returnMode = ComposeMode::None;
	stage.savedExprStack.assign(1, ExprFrame{});

	m_flowEditLine = callSymbol->line;
	m_exprStack.assign(1, ExprFrame{}); // fresh compose for the argument being widened
	m_exprHasPendingGroup = false;
	enterCompose(ComposeMode::CallArgValue, callStagePrefix());
	return true;
}

bool ScriptEditor::tryWidenValueCallEdit()
{
	if (m_editChainExpr != nullptr || m_editSlot.kind != SlotRef::Kind::CallArgumentValue || m_editSlot.parent == nullptr)
		return false;
	DSLSymbol* callSymbol = m_editSlot.parent;
	if (callSymbol->line == nullptr || callSymbol->line->head() == callSymbol)
		return false;
	DSLCodeLine& line = *callSymbol->line;

	// Walks outward through every call that nests this one. Each level becomes its own CallStage, as forward authoring builds them.
	struct Level { DSLSymbol* call; int argIndex; }; // argIndex = the argument OF THIS CALL the peel re-enters at
	oc::vector<Level> levels{ { callSymbol, m_editSlot.argIndex } };
	while (line.head() != levels.back().call && levels.size() <= line.symbols.size())
	{
		// Finds the call holding this level as an argument: a scan, since the line's symbols are flat.
		DSLSymbol* child = levels.back().call;
		DSLSymbol* outer = nullptr;
		int outerArg = -1;
		for (const oc::unique_ptr<DSLSymbol>& s : line.symbols)
		{
			if (s->type != ST::FunctionCall)
				continue;
			const DSLSymbol::FunctionCall& candidate = oc::get<DSLSymbol::FunctionCall>(s->data);
			for (size_t i = 0; i < candidate.arguments.size() && outer == nullptr; ++i)
				if (candidate.arguments[i].value == child)
				{
					outer = s.get();
					outerArg = static_cast<int>(i);
				}
			if (outer != nullptr)
				break;
		}
		if (outer == nullptr)
			break;
		levels.push_back({ outer, outerArg });
	}
	oc::reverse(levels.begin(), levels.end());

	// Resolves everything restorable before any state changes, so a refusal leaves no trace.
	struct Restored { DSLSymbol* func; DSLSymbol* receiver; oc::string receiverPath; oc::vector<PendingExprChain> argChains; };
	oc::vector<Restored> restored;
	for (const Level& level : levels)
	{
		const DSLSymbol::FunctionCall& call = oc::get<DSLSymbol::FunctionCall>(level.call->data);
		if (call.functionSymbol == nullptr)
			return false;
		const DSLSymbol::FunctionDeclaration& callee = oc::get<DSLSymbol::FunctionDeclaration>(call.functionSymbol->data);
		if (level.argIndex < 0 || level.argIndex >= static_cast<int>(call.arguments.size())
			|| (callee.isVariadic ? call.arguments.size() < callee.parameterVarDeclarations.size()
				: call.arguments.size() != callee.parameterVarDeclarations.size()))
			return false;
		Restored& entry = restored.emplace_back();
		entry.func = call.functionSymbol;
		if (call.receiver != nullptr && !receiverChainToRoot(call.receiver, entry.receiver, entry.receiverPath))
			return false;
		for (int i = 0; i < level.argIndex; ++i)
		{
			PendingExprChain chain;
			if (!chainFromSymbol(call.arguments[i].value, chain))
				return false;
			entry.argChains.push_back(oc::move(chain));
		}
	}

	// The outermost call's slot decides the context the stack returns into (statement, declaration or assignment).
	DSLSymbol* head = line.head();
	DSLSymbol* outermost = levels[0].call;
	ComposeMode returnMode = ComposeMode::None;
	if (head == outermost)
	{
		m_flowEditLine = &line; // a call STATEMENT: peeling past its first argument deletes the line
	}
	else if (head != nullptr && head->type == ST::VariableDeclaration
		&& oc::get<DSLSymbol::VariableDeclaration>(head->data).initialValue == outermost)
	{
		m_redeclareTarget = head;
		m_pendingDeclareType = declaredTypeOf(head);
		m_pendingDeclareName = oc::get<DSLSymbol::VariableDeclaration>(head->data).name;
		returnMode = ComposeMode::DeclareValue;
	}
	else if (head != nullptr && head->type == ST::Expression)
	{
		const DSLSymbol::Expression& assign = oc::get<DSLSymbol::Expression>(head->data);
		DSLSymbol* targetRoot = nullptr;
		oc::string targetPath;
		if (assign.operators.size() == 1 && dslIsAssignOperator(assign.operators[0])
			&& assign.operands.size() == 2 && assign.operands[1] == outermost
			&& receiverChainToRoot(assign.operands[0], targetRoot, targetPath))
		{
			m_reassignEditExpr = head;
			m_reassignTarget = targetRoot;
			m_reassignMemberPath = splitMemberPath(targetPath);
			returnMode = ComposeMode::ReassignValue;
		}
		else
		{
			return false;
		}
	}
	else
	{
		return false;
	}

	m_callStack.clear();
	// The lead is "type name = " / "target op = " for a value, empty for a statement. Each level's lead is the enclosing
	// stage's full prefix, so the stages are built outermost first.
	oc::string lead = exprBasePrefixFor(returnMode);
	for (size_t i = 0; i < restored.size(); ++i)
	{
		CallStage& stage = m_callStack.emplace_back();
		stage.func = restored[i].func;
		stage.receiver = restored[i].receiver;
		stage.receiverPath = oc::move(restored[i].receiverPath);
		stage.argChains = oc::move(restored[i].argChains);
		// Only the outermost resumes the owning context; an inner one resumes the argument of the stage around it.
		stage.returnMode = (i == 0) ? returnMode : ComposeMode::CallArgValue;
		stage.outerLeadText = lead;
		stage.savedExprStack.assign(1, ExprFrame{});
		lead = callStagePrefix();
	}

	m_exprStack.assign(1, ExprFrame{});
	m_exprHasPendingGroup = false;
	enterCompose(ComposeMode::CallArgValue, callStagePrefix());
	return true;
}

// Backspace on a comparison value peels it back into its staged flow.
bool ScriptEditor::tryWidenComparisonValueEdit()
{
	if (m_editChainExpr == nullptr || m_editChainExpr->line == nullptr)
		return false;
	DSLSymbol* cmp = m_editChainExpr;
	const DSLSymbol::Expression& e = oc::get<DSLSymbol::Expression>(cmp->data);
	if (e.operands.size() != 2 || e.operators.size() != 1 || !dslIsComparisonOperator(e.operators[0]))
		return false;
	DSLCodeLine* line = cmp->line;
	DSLSymbol* head = line->head();
	if (head == nullptr)
		return false;

	const bool reopenRight = (m_editOperandIndex == 1);
	PendingExprChain left;
	if (reopenRight && !chainFromSymbol(e.operands[0], left))
		return false;

	if (head->type == ST::VariableDeclaration
		&& oc::get<DSLSymbol::VariableDeclaration>(head->data).initialValue == cmp)
	{
		// A plain local declaration's initializer: restores the whole-line re-declare context.
		const DSLSymbol::VariableDeclaration& decl = oc::get<DSLSymbol::VariableDeclaration>(head->data);
		m_redeclareTarget = head;
		m_pendingDeclareType = oc::get<DSLSymbol::TypeDeclaration>(decl.typeSymbol->data).type;
		m_pendingDeclareName = decl.name;
		m_conditionValueReturnMode = ComposeMode::DeclareValue;
	}
	else if (head->type == ST::Expression)
	{
		const DSLSymbol::Expression& assign = oc::get<DSLSymbol::Expression>(head->data);
		if (assign.operators.empty() || !dslIsAssignOperator(assign.operators[0])
			|| assign.operands.size() != 2 || assign.operands[1] != cmp
			|| assign.operands[0]->type != ST::VariableReference)
			return false;
		m_reassignEditExpr = head;
		m_reassignTarget = oc::get<DSLSymbol::VariableReference>(assign.operands[0]->data).declaration;
		m_conditionValueReturnMode = ComposeMode::ReassignValue;
	}
	else
	{
		return false;
	}

	m_logicalTerms.clear();
	m_logicalOps.clear();
	if (reopenRight)
	{
		m_conditionLeftChain = left;
		m_conditionOp = e.operators[0];
		enterChainStage(ComposeMode::ConditionRight);
	}
	else
	{
		enterChainStage(ComposeMode::ConditionLeft);
	}
	return true;
}

// EditExpr confirm: splices the composed segment in per the state beginEditExprReplace / beginEditExprInsert captured.
void ScriptEditor::applyEditExpr(const oc::vector<PendingExprTerm>& terms, const oc::vector<DSLOperator>& ops)
{
	const SlotRef slot = m_editSlot;
	DSLSymbol* chainExpr = m_editChainExpr;
	const int operandIndex = m_editOperandIndex;
	const bool insert = m_editInsert;
	const DSLOperator leadOp = m_editLeadOp;
	DSLSymbol* anchor = m_editAnchorSymbol;
	cancelCompose();

	if (slot.line == nullptr)
		return;
	DSLCodeLine& line = *slot.line;
	DSLSymbol* originalHead = line.head();

	oc::vector<DSLSymbol*> built;
	built.reserve(terms.size());
	for (const PendingExprTerm& term : terms)
		built.push_back(buildExpressionTerm(term, line));

	if (chainExpr != nullptr)
	{
		DSLSymbol::Expression& e = oc::get<DSLSymbol::Expression>(chainExpr->data);
		if (insert)
		{
			// The segment slides in right after the anchor operand.
			e.operands.insert(e.operands.begin() + operandIndex + 1, built.begin(), built.end());
			oc::vector<DSLOperator> newOps{ leadOp };
			newOps.insert(newOps.end(), ops.begin(), ops.end());
			e.operators.insert(e.operators.begin() + operandIndex, newOps.begin(), newOps.end());
		}
		else if (built.size() == 1)
		{
			e.operands[operandIndex] = built[0];
		}
		else if (e.operators.empty() || dslIsArithmeticOperator(e.operators[0]))
		{
			// A multi-term segment replacing one term of an arithmetic chain splices in flat.
			e.operands[operandIndex] = built[0];
			e.operands.insert(e.operands.begin() + operandIndex + 1, built.begin() + 1, built.end());
			e.operators.insert(e.operators.begin() + operandIndex, ops.begin(), ops.end());
		}
		else
		{
			// A comparison or assignment side becomes one nested sub-chain: structural Expressions stay binary.
			e.operands[operandIndex] = pushSymbol(line, ST::Expression, DSLSymbol::Expression{ built, ops });
		}
	}
	else if (insert)
	{
		// The occupant becomes the first operand of a fresh chain.
		oc::vector<DSLSymbol*> operands{ anchor };
		operands.insert(operands.end(), built.begin(), built.end());
		oc::vector<DSLOperator> operators{ leadOp };
		operators.insert(operators.end(), ops.begin(), ops.end());
		writeSlot(slot, pushSymbol(line, ST::Expression, DSLSymbol::Expression{ operands, operators }));
	}
	else
	{
		writeSlot(slot, built.size() == 1 ? built[0]
			: pushSymbol(line, ST::Expression, DSLSymbol::Expression{ built, ops }));
	}

	restoreHeadAndCollect(line, originalHead);
	selectExpressionTail(built.back());
}

// Enter (not composing) inserts a blank statement after the cursor's line, one level deeper when that line opens a block.
// On a synthetic `end` the new line goes after the whole block, in the enclosing scope.
void ScriptEditor::insertLineAfterCursor()
{
	if (m_formatted.empty() || m_cursorLine < 0 || m_cursorLine >= static_cast<int>(m_formatted.size()))
		return;
	const SyntaxLine& curLine = m_formatted[m_cursorLine];

	if (curLine.sourceLine != nullptr)
	{
		DSLCodeLine& line = *curLine.sourceLine;
		const int newScopeLevel = Syntax::isBlockOpener(line.head()) ? line.scopeLevel + 1 : line.scopeLevel;
		m_pendingSelectTarget = seedStatementPlaceholder(insertLineAfter(line, newScopeLevel));
		return;
	}

	if (curLine.endOfSymbol == nullptr || curLine.endOfSymbol->line == nullptr)
		return;

	DSLCodeLine& header = *curLine.endOfSymbol->line;
	const int headerIndex = dslLineIndex(m_document.file, &header);
	if (headerIndex < 0)
		return;

	// After the block's last line (or the header, if the body is empty), at the header's own level.
	DSLCodeLine& lastBodyLine = *m_document.file.lines[dslBlockEnd(m_document.file, headerIndex) - 1];
	m_pendingSelectTarget = seedStatementPlaceholder(insertLineAfter(lastBodyLine, header.scopeLevel));
}

// Removes `line`. The cursor moves to the line above, which keeps its formatted index.
void ScriptEditor::deleteLine(DSLCodeLine& line)
{
	auto& lines = m_document.file.lines;
	const int index = dslLineIndex(m_document.file, &line);
	if (index < 0)
		return;

	lines.erase(lines.begin() + index);

	m_pendingSelectLineEnd = oc::max(0, m_cursorLine - 1);
}

// True when an if has no attached elseif/else chain, or every branch of it is empty. Gates deleteBlockKeepBody.
bool ScriptEditor::attachedElseChainEmpty(const DSLSymbol* headSymbol) const
{
	if (headSymbol == nullptr || headSymbol->line == nullptr)
		return false;
	const auto& lines = m_document.file.lines;

	const int headerIndex = dslLineIndex(m_document.file, headSymbol->line);
	if (headerIndex < 0)
		return false;

	const int headerScopeLevel = lines[headerIndex]->scopeLevel;
	int i = dslBlockEnd(m_document.file, headerIndex);

	while (i < static_cast<int>(lines.size()) && lines[i]->scopeLevel == headerScopeLevel)
	{
		const DSLSymbol* branchHead = lines[i]->head();
		if (branchHead == nullptr || branchHead->type != ST::FlowControl)
			break;
		const DSLFlowControl control = oc::get<DSLSymbol::FlowControl>(branchHead->data).control;
		if (control != DSLFlowControl::ElseIf && control != DSLFlowControl::Else)
			break;

		if (!isBlockBodyEmpty(branchHead))
			return false;

		i = dslBlockEnd(m_document.file, i);
	}
	return true;
}

// Backspace on an if/while keyword: removes the header and its `end`, and un-nests the body one level so its contents stay.
// The attached else chain (verified empty) goes too. `headSymbol` is the FlowControl symbol.
void ScriptEditor::deleteBlockKeepBody(DSLSymbol* headSymbol)
{
	if (headSymbol == nullptr || headSymbol->line == nullptr)
		return;
	DSLCodeLine& header = *headSymbol->line;
	auto& lines = m_document.file.lines;

	const int headerIndex = dslLineIndex(m_document.file, &header);
	if (headerIndex < 0)
		return;

	int bodyEnd = headerIndex + 1;
	for (; bodyEnd < static_cast<int>(lines.size()) && lines[bodyEnd]->scopeLevel > header.scopeLevel; ++bodyEnd)
		lines[bodyEnd]->scopeLevel -= 1;

	// Consumes the attached elseif/else chain (already verified empty), always at bodyEnd.
	while (bodyEnd < static_cast<int>(lines.size()) && lines[bodyEnd]->scopeLevel == header.scopeLevel)
	{
		const DSLSymbol* branchHead = lines[bodyEnd]->head();
		if (branchHead == nullptr || branchHead->type != ST::FlowControl)
			break;
		const DSLFlowControl control = oc::get<DSLSymbol::FlowControl>(branchHead->data).control;
		if (control != DSLFlowControl::ElseIf && control != DSLFlowControl::Else)
			break;

		lines.erase(lines.begin() + bodyEnd, lines.begin() + dslBlockEnd(m_document.file, bodyEnd));
	}

	lines.erase(lines.begin() + headerIndex);

	// Same cursor landing as deleteLine.
	m_pendingSelectLineEnd = oc::max(0, m_cursorLine - 1);
}

// True when the block has no body, or one blank placeholder line. Two blank lines are not empty.
bool ScriptEditor::isBlockBodyEmpty(const DSLSymbol* headSymbol) const
{
	if (headSymbol == nullptr || headSymbol->line == nullptr)
		return false;

	const int headerIndex = dslLineIndex(m_document.file, headSymbol->line);
	if (headerIndex < 0)
		return false;

	const int bodyEnd = dslBlockEnd(m_document.file, headerIndex);
	if (bodyEnd == headerIndex + 1)
		return true; // no body lines at all
	return bodyEnd == headerIndex + 2 && isBlankStatementDSLLine(*m_document.file.lines[headerIndex + 1]);
}

// True when the body is empty, or holds only one `return` line.
bool ScriptEditor::isFunctionBodyDeletable(const DSLSymbol* headSymbol) const
{
	if (isBlockBodyEmpty(headSymbol))
		return true;
	if (headSymbol == nullptr || headSymbol->line == nullptr)
		return false;
	const int headerIndex = dslLineIndex(m_document.file, headSymbol->line);
	if (headerIndex < 0 || dslBlockEnd(m_document.file, headerIndex) != headerIndex + 2)
		return false;
	const DSLSymbol* bodyHead = m_document.file.lines[headerIndex + 1]->head();
	return bodyHead != nullptr && bodyHead->type == ST::FlowControl
		&& oc::get<DSLSymbol::FlowControl>(bodyHead->data).control == DSLFlowControl::Return;
}

// True when `line` is the bottom return of a non-Void function. Backspace refuses to delete it.
bool ScriptEditor::isProtectedBottomReturn(const DSLCodeLine* line) const
{
	if (line == nullptr)
		return false;
	const DSLSymbol* head = line->head();
	if (head == nullptr || head->type != ST::FlowControl
		|| oc::get<DSLSymbol::FlowControl>(head->data).control != DSLFlowControl::Return)
		return false;
	const int lineIndex = dslLineIndex(m_document.file, line);
	if (lineIndex < 0)
		return false;
	const int headerIndex = dslEnclosingFunctionHeader(m_document.file, lineIndex);
	if (headerIndex < 0)
		return false;
	const DSLCodeLine& headerLine = *m_document.file.lines[headerIndex];
	if (oc::get<DSLSymbol::FunctionDeclaration>(headerLine.head()->data).returnType == DSLType::Void)
		return false;
	// Physically last in the function and at body level, not nested in a trailing block.
	return lineIndex == dslBlockEnd(m_document.file, headerIndex) - 1
		&& line->scopeLevel == headerLine.scopeLevel + 1;
}

// The one place a return-type change reconciles the function's returns.
void ScriptEditor::applyFunctionReturnChange(DSLSymbol* funcSymbol, DSLType newReturnType)
{
	if (funcSymbol == nullptr || funcSymbol->line == nullptr)
		return;
	auto& lines = m_document.file.lines;
	const int headerIndex = dslLineIndex(m_document.file, funcSymbol->line);
	if (headerIndex < 0)
		return;

	// Every `return` line goes, at any depth: their values were typed against the old return type.
	// Walks backward, so erasing never disturbs the indices still to visit.
	for (int i = dslBlockEnd(m_document.file, headerIndex) - 1; i > headerIndex; --i)
	{
		const DSLSymbol* head = lines[i]->head();
		if (head != nullptr && head->type == ST::FlowControl
			&& oc::get<DSLSymbol::FlowControl>(head->data).control == DSLFlowControl::Return)
			lines.erase(lines.begin() + i);
	}

	if (newReturnType == DSLType::Void)
		return;

	// Seeds a `return` at the end of the body and opens its compose on the next render.
	DSLCodeLine& returnLine = insertLineAfter(*lines[dslBlockEnd(m_document.file, headerIndex) - 1],
		funcSymbol->line->scopeLevel + 1);
	m_pendingSelectTarget = seedStatementPlaceholder(returnLine);
	m_pendingComposeReturnValue = true;
}

// Backspace on an empty block header: removes the header, its blank body and its `end` in one range erase.
// An attached else chain goes too, since a continuation with no header dangles.
void ScriptEditor::deleteEmptyBlock(DSLSymbol* headSymbol)
{
	if (headSymbol == nullptr || headSymbol->line == nullptr)
		return;
	auto& lines = m_document.file.lines;

	const int headerIndex = dslLineIndex(m_document.file, headSymbol->line);
	if (headerIndex < 0)
		return;

	const int headerScopeLevel = lines[headerIndex]->scopeLevel;
	const int bodyEnd = dslBlockEnd(m_document.file, headerIndex);

	while (bodyEnd < static_cast<int>(lines.size()) && lines[bodyEnd]->scopeLevel == headerScopeLevel)
	{
		const DSLSymbol* branchHead = lines[bodyEnd]->head();
		if (branchHead == nullptr || branchHead->type != ST::FlowControl)
			break;
		const DSLFlowControl control = oc::get<DSLSymbol::FlowControl>(branchHead->data).control;
		if (control != DSLFlowControl::ElseIf && control != DSLFlowControl::Else)
			break;

		lines.erase(lines.begin() + bodyEnd, lines.begin() + dslBlockEnd(m_document.file, bodyEnd));
	}

	lines.erase(lines.begin() + headerIndex, lines.begin() + bodyEnd);

	m_pendingSelectLineEnd = oc::max(0, m_cursorLine - 1);
}

void ScriptEditor::handleKeyEvent(const SDL_Event& evt)
{
	if (evt.type != SDL_EVENT_KEY_DOWN)
		return;
	if (ImGui::GetIO().WantTextInput)
		return;
	if (!m_hasFocus || m_formatted.empty())
		return;

	const bool shift = (evt.key.mod & SDL_KMOD_SHIFT) != 0;
	const bool ctrl = (evt.key.mod & SDL_KMOD_CTRL) != 0;
	// A modifier key press comes before the key it modifies. It must not end a selection or clear the status line.
	if (evt.key.scancode >= SDL_SCANCODE_LCTRL && evt.key.scancode <= SDL_SCANCODE_RGUI)
		return;

	const bool composing = m_composeMode != ComposeMode::None;
	const bool forSeedFresh = m_forSeedFresh;
	m_forSeedFresh = false;
	m_statusMessage.clear();
	m_undoDirty = true;

	static constexpr uint16 c_kmodAlt = 0x0100u | 0x0200u; // SDL_KMOD_LALT | SDL_KMOD_RALT
	const bool alt = (evt.key.mod & c_kmodAlt) != 0;
	const bool verticalArrow = evt.key.scancode == SDL_SCANCODE_UP || evt.key.scancode == SDL_SCANCODE_DOWN;
	if (composing && alt && verticalArrow)
	{
		setNotice("Finish this edit first: Enter commits, Esc cancels.");
		return;
	}
	if (!composing)
	{
		if (alt && verticalArrow)
		{
			moveSelectedLines(evt.key.scancode == SDL_SCANCODE_UP ? -1 : +1);
			return;
		}
		if (shift && verticalArrow)
		{
			extendLineSelection(evt.key.scancode == SDL_SCANCODE_UP ? -1 : +1);
			return;
		}
		if (hasLineSelection())
		{
			if (ctrl && evt.key.scancode == SDL_SCANCODE_C)
			{
				copySelection();
				return;
			}
			if ((ctrl && evt.key.scancode == SDL_SCANCODE_X) || evt.key.scancode == SDL_SCANCODE_DELETE || evt.key.scancode == SDL_SCANCODE_BACKSPACE)
			{
				if (ctrl && evt.key.scancode == SDL_SCANCODE_X)
					copySelection();
				deleteSelectedLines();
				return;
			}
			const bool wasEscape = evt.key.scancode == SDL_SCANCODE_ESCAPE;
			m_selectAnchor = -1; // anything else acts on the cursor alone
			if (wasEscape)
				return;
		}
	}

	if (ctrl && (evt.key.scancode == SDL_SCANCODE_Z || evt.key.scancode == SDL_SCANCODE_Y))
	{
		stepUndo(/*redo*/ evt.key.scancode == SDL_SCANCODE_Y || shift);
		return;
	}
	if (ctrl && evt.key.scancode == SDL_SCANCODE_X)
	{
		if (!composing)
		{
			copySelection();
			deleteCurrentStatement();
		}
		return;
	}
	// Ctrl+S saves from anywhere: a compose never touches the document, so the disk gets the committed state.
	if (ctrl && evt.key.scancode == SDL_SCANCODE_S)
	{
		saveDocument();
		return;
	}
	if (ctrl && evt.key.scancode == SDL_SCANCODE_C)
	{
		copySelection();
		return;
	}
	if (ctrl && evt.key.scancode == SDL_SCANCODE_V)
	{
		pasteClipboard();
		return;
	}

	switch (static_cast<int>(evt.key.scancode))
	{
	// While composing, a cursor key leaves an edit only when no typed text would be lost.
	case SDL_SCANCODE_LEFT:
	case SDL_SCANCODE_RIGHT:
		if (composing && composeHasContent())
		{
			setNotice("Backspace steps back, Esc cancels this edit.");
			return;
		}
		cancelCompose();
		moveHorizontal(evt.key.scancode == SDL_SCANCODE_LEFT ? -1 : +1);
		return;
	case SDL_SCANCODE_DELETE:
		if (!composing)
			deleteCurrentStatement();
		return;
	case SDL_SCANCODE_PAGEUP:
	case SDL_SCANCODE_PAGEDOWN:
		if (!composing)
			moveVertical(evt.key.scancode == SDL_SCANCODE_PAGEUP ? -20 : +20);
		return;
	case SDL_SCANCODE_TAB:
		// Tab confirms the candidate like Space, but never commits the line. Without a compose it moves horizontally.
		if (composing) confirmCompose(/*allowCommit*/ false); else moveHorizontal(shift ? -1 : +1);
		return;
	case SDL_SCANCODE_HOME:
	case SDL_SCANCODE_END:
		if (composing && composeHasContent())
		{
			setNotice("Backspace steps back, Esc cancels this edit.");
			return;
		}
		cancelCompose();
		if (ctrl)
		{
			m_cursorLine = evt.key.scancode == SDL_SCANCODE_HOME ? 0 : oc::max(0, static_cast<int>(m_formatted.size()) - 1);
			m_cursorSpan = 0;
		}
		else if (evt.key.scancode == SDL_SCANCODE_HOME)
			moveHome();
		else
			moveEnd();
		return;
	case SDL_SCANCODE_UP:
		if (hasCandidateList() && !m_candidates.empty())
		{
			m_candidateSelected = (m_candidateSelected - 1 + static_cast<int>(m_candidates.size())) % static_cast<int>(m_candidates.size());
			m_candidateNavigated = true;
		}
		else if (!composing)
			moveVertical(-1);
		return;
	case SDL_SCANCODE_DOWN:
		if (hasCandidateList() && !m_candidates.empty())
		{
			m_candidateSelected = (m_candidateSelected + 1) % static_cast<int>(m_candidates.size());
			m_candidateNavigated = true;
		}
		else if (!composing)
			moveVertical(+1);
		return;
	case SDL_SCANCODE_BACKSPACE:
		if (!composing)
		{
			const SyntaxSpan* span = currentSpan(m_formatted, m_cursorLine, m_cursorSpan);
			const DSLFlowControl* selectedControl = (span != nullptr && span->symbol != nullptr && span->symbol->type == ST::FlowControl)
				? &oc::get<DSLSymbol::FlowControl>(span->symbol->data).control : nullptr;
			// The function's NAME span (LineHead). Its return-type span (Kind::FunctionReturnType) is handled in beginCompose.
			const bool selectedFunctionHeader = span != nullptr && span->symbol != nullptr
				&& span->symbol->type == ST::FunctionDeclaration && span->slot.kind == SlotRef::Kind::LineHead;
			// A local declaration's type span, not a parameter's or a for-loop counter's. Backspace removes the whole line.
			DSLSymbol* selectedDeclarationType = nullptr;
			if (span != nullptr && span->symbol != nullptr && span->symbol->type == ST::TypeDeclaration && span->symbol->line != nullptr)
			{
				DSLSymbol* ownerHead = span->symbol->line->head();
				if (ownerHead != nullptr && ownerHead->type == ST::VariableDeclaration
					&& oc::get<DSLSymbol::VariableDeclaration>(ownerHead->data).typeSymbol == span->symbol)
					selectedDeclarationType = ownerHead;
			}
			// A bare assignment's operator span or a call statement's name span (LineHead only; nested uses have other slot kinds).
			const bool selectedAssignmentStatement = span != nullptr && span->symbol != nullptr
				&& span->symbol->type == ST::Expression && span->slot.kind == SlotRef::Kind::LineHead;
			const bool selectedCallStatement = span != nullptr && span->symbol != nullptr
				&& span->symbol->type == ST::FunctionCall && span->slot.kind == SlotRef::Kind::LineHead;
			// Chain operators and their operands delete in place. Comparison and assign operators never qualify.
			const bool selectedChainOperator = span != nullptr && span->symbol != nullptr
				&& span->symbol->type == ST::Expression && span->operatorIndex >= 0
				&& dslIsChainOperator(oc::get<DSLSymbol::Expression>(span->symbol->data).operators[span->operatorIndex]);
			bool selectedChainOperand = false;
			if (span != nullptr && span->slot.kind == SlotRef::Kind::ExpressionOperand)
			{
				const DSLSymbol::Expression& chain = oc::get<DSLSymbol::Expression>(span->slot.parent->data);
				const int adjacentOp = (span->slot.argIndex > 0) ? span->slot.argIndex - 1 : 0;
				selectedChainOperand = adjacentOp < static_cast<int>(chain.operators.size())
					&& dslIsChainOperator(chain.operators[adjacentOp]);
			}

			if (selectedControl != nullptr && (*selectedControl == DSLFlowControl::If || *selectedControl == DSLFlowControl::While))
			{
				if (attachedElseChainEmpty(span->symbol))
					deleteBlockKeepBody(span->symbol);
				else
					showError("Not deleted: its elseif / else branches still have content.");
			}
			else if (selectedControl != nullptr && (*selectedControl == DSLFlowControl::Else || *selectedControl == DSLFlowControl::ElseIf))
			{
				// A non-empty branch is never merged into the preceding one: that would change which condition guards its statements.
				if (isBlockBodyEmpty(span->symbol))
					deleteLine(*span->symbol->line);
				else
					showError("Not deleted: this branch still has content.");
			}
			else if (selectedFunctionHeader)
			{
				if (isLockedEntryFunction(span->symbol))
				{
					showError("An entry point goes away through its EXPORTS checkbox.");
					return;
				}
				// No fallback to beginCompose() here: a stray keystroke would replace the whole header.
				if (!isFunctionBodyDeletable(span->symbol))
					showError("Not deleted: the function's body still has content.");
				else if (AutoCompleteRules::isFunctionReferenced(span->symbol, m_document.file))
					showError("Not deleted: the function is still called.");
				else
					deleteEmptyBlock(span->symbol);
			}
			else if (span != nullptr && span->slot.kind == SlotRef::Kind::FunctionReturnType)
			{
				// An entry point's header is fixed by the ABI and never re-opens.
				if (isLockedEntryFunction(span->symbol))
					return;
				// A set return type clears first, unless a call uses the result. Otherwise the header re-opens (beginWidenFunctionHeader).
				DSLSymbol::FunctionDeclaration& f = oc::get<DSLSymbol::FunctionDeclaration>(span->symbol->data);
				if (f.returnType != DSLType::Void && !AutoCompleteRules::isFunctionResultUsed(span->symbol, m_document.file))
				{
					f.returnType = DSLType::Void;
					applyFunctionReturnChange(span->symbol, DSLType::Void); // a void function returns nothing -- its return lines go too
					m_pendingSelectLineEnd = m_cursorLine; // stay at the header's end (the now-blank span)
				}
				else
				{
					beginWidenFunctionHeader(span->symbol);
				}
			}
			else if (selectedControl != nullptr && (*selectedControl == DSLFlowControl::For
				|| *selectedControl == DSLFlowControl::ForEach || *selectedControl == DSLFlowControl::IfExist))
			{
				// Only when the body is empty: its statements usually use the name the header binds.
				if (isBlockBodyEmpty(span->symbol) && attachedElseChainEmpty(span->symbol))
					deleteEmptyBlock(span->symbol);
				else
					showError("Not deleted: its body uses what the header binds, so empty the body first.");
			}
			else if (selectedDeclarationType != nullptr)
			{
				if (!AutoCompleteRules::isVariableReferenced(selectedDeclarationType, m_document.file))
					deleteLine(*selectedDeclarationType->line);
				else
					showError("Not deleted: the variable is still used.");
			}
			else if (span != nullptr && span->groupClose)
			{
				// Backspace on a group's ')' reopens the group (beginReopenGroup). A group that cannot round-trip is edited whole.
				if (!beginReopenGroup(*span))
					beginCompose();
			}
			else if (selectedChainOperator)
			{
				deleteChainOperator(span->symbol, span->operatorIndex);
			}
			else if (selectedChainOperand)
			{
				deleteChainOperand(span->slot.parent, span->slot.argIndex);
			}
			else if ((selectedControl != nullptr && (*selectedControl == DSLFlowControl::Return || *selectedControl == DSLFlowControl::Break))
				|| selectedAssignmentStatement || selectedCallStatement)
			{
				// A non-Void function's bottom return is kept.
				if (span->symbol->line != nullptr && !isProtectedBottomReturn(span->symbol->line))
					deleteLine(*span->symbol->line);
				else
					showError("Not deleted: a function with a return type keeps its last return.");
			}
			else if (m_cursorLine >= 0 && m_cursorLine < static_cast<int>(m_formatted.size()) && isBlankStatementLine(m_formatted[m_cursorLine]))
			{
				deleteLine(*m_formatted[m_cursorLine].sourceLine);
			}
			else
			{
				beginCompose();
			}
		}
		else if (!m_pendingWord.empty())
		{
			if (ctrl)
				m_pendingWord.clear();
			else
				m_pendingWord.pop_back();
			if (hasCandidateList())
				refreshCandidates();
		}
		else if (isChainComposeMode())
		{
			// Undoes one action at a time in the compound expression being composed.
			if (m_exprHasPendingGroup && !m_exprPendingGroup.isGroup)
			{
				// A resolved call un-resolves to its name. A dot-call reopens the receiver's member picker, since the bare name would not resolve.
				PendingExprTerm resolved = oc::move(m_exprPendingGroup);
				m_exprHasPendingGroup = false;
				m_composePrefix = exprBasePrefix() + exprComposePrefixFromStack(); // now excludes the term itself
				if (tryRestoreMemberTermIntoMemberSelect(resolved))
				{
					// A member term reopens in the stage that authored it: its segments peel from there.
				}
				else if (resolved.candidate.kind == Candidate::Kind::Function && resolved.candidate.receiver != nullptr)
				{
					const oc::string name = resolved.candidate.label;
					const oc::string receiverPath = resolved.candidate.receiverPath;
					enterMemberSelect(resolved.candidate.receiver);
					restoreMemberPath(receiverPath);
					m_pendingWord = name;
					refreshCandidates();
				}
				else
				{
					m_pendingWord = resolved.candidate.label;
					refreshCandidates();
				}
			}
			else if (m_exprHasPendingGroup)
			{
				// Undoes the ')' that resolved this group: reopens it with its last term back in the box. The operator before that term stays.
				ExprFrame reopened{ oc::move(m_exprPendingGroup.groupTerms), oc::move(m_exprPendingGroup.groupOps) };
				m_exprHasPendingGroup = false;
				PendingExprTerm lastTerm = oc::move(reopened.terms.back());
				reopened.terms.pop_back();
				m_exprStack.push_back(oc::move(reopened));
				restoreTermIntoBox(oc::move(lastTerm));
			}
			else if (m_exprStack.size() > 1 && m_exprStack.back().terms.empty())
			{
				m_exprStack.pop_back();
			}
			else if (!m_exprStack.back().ops.empty())
			{
				// The operator and the term before it were committed by one keystroke, so both come back together.
				ExprFrame& frame = m_exprStack.back();
				PendingExprTerm lastTerm = oc::move(frame.terms.back());
				frame.terms.pop_back();
				frame.ops.pop_back();
				restoreTermIntoBox(oc::move(lastTerm));
			}
			else if (m_composeMode == ComposeMode::DeclareValue)
			{
				enterCompose(ComposeMode::DeclareName, oc::string(dslTypeName(m_pendingDeclareType)) + " ", m_pendingDeclareName);
			}
			else if (m_composeMode == ComposeMode::EditExpr && !m_editInsert && m_editChainExpr == nullptr
				&& m_editSlot.kind == SlotRef::Kind::VariableDeclarationInitialValue
				&& m_editSlot.parent != nullptr && m_editSlot.parent->line != nullptr
				&& m_editSlot.parent->line->head() == m_editSlot.parent)
			{
				// An empty whole-initializer edit on a local declaration widens into the staged Declare flow at its value stage.
				m_redeclareTarget = m_editSlot.parent;
				const DSLSymbol::VariableDeclaration& decl = oc::get<DSLSymbol::VariableDeclaration>(m_redeclareTarget->data);
				m_pendingDeclareType = oc::get<DSLSymbol::TypeDeclaration>(decl.typeSymbol->data).type;
				m_pendingDeclareName = decl.name;
				enterChainStage(ComposeMode::DeclareValue);
			}
			else if (m_composeMode == ComposeMode::EditExpr && !m_editInsert && m_editChainExpr != nullptr
				&& m_editOperandIndex == 1 && m_editChainExpr->line != nullptr
				&& m_editChainExpr->line->head() == m_editChainExpr)
			{
				// An empty right-hand value on an assignment statement widens into the staged Reassign flow, operator and member path restored.
				const DSLSymbol::Expression& assign = oc::get<DSLSymbol::Expression>(m_editChainExpr->data);
				DSLSymbol* targetRoot = nullptr;
				oc::string targetPath;
				if (!assign.operators.empty() && dslIsAssignOperator(assign.operators[0])
					&& receiverChainToRoot(assign.operands[0], targetRoot, targetPath))
				{
					m_reassignEditExpr = m_editChainExpr;
					m_reassignTarget = targetRoot;
					m_reassignMemberPath = splitMemberPath(targetPath);
					enterChainStage(ComposeMode::ReassignValue);
				}
				else
				{
					cancelCompose(); // a LineHead chain that isn't an assignment shouldn't exist -- bail cleanly
				}
			}
			else if (m_composeMode == ComposeMode::EditExpr && !m_editInsert && tryWidenFlowHeaderEdit())
			{
				// Widens into the matching staged flow. The header changes only when that flow re-confirms in full.
			}
			else if (m_composeMode == ComposeMode::EditExpr && !m_editInsert && tryWidenCallStatementEdit())
			{
				// Widens a call statement's argument into the staged CallArgValue flow, earlier arguments restored.
			}
			else if (m_composeMode == ComposeMode::EditExpr && !m_editInsert && tryWidenValueCallEdit())
			{
				// Widens a call value's argument. The owning statement's flow becomes the suspended return context.
			}
			else if (m_composeMode == ComposeMode::EditExpr && !m_editInsert && tryWidenComparisonValueEdit())
			{
				// Widens a comparison value's operands into the staged comparison flow.
			}
			else if (m_composeMode == ComposeMode::EditExpr && !m_editInsert && m_editChainExpr != nullptr)
			{
				// Removes the emptied operand with its adjacent chain operator. A structural operand cannot be half-deleted, so it cancels.
				DSLSymbol* chainExpr = m_editChainExpr;
				const int operandIndex = m_editOperandIndex;
				const DSLSymbol::Expression& chain = oc::get<DSLSymbol::Expression>(chainExpr->data);
				const int adjacentOp = (operandIndex > 0) ? operandIndex - 1 : 0;
				const bool deletable = adjacentOp < static_cast<int>(chain.operators.size())
					&& dslIsChainOperator(chain.operators[adjacentOp]);
				cancelCompose();
				if (deletable)
					deleteChainOperand(chainExpr, operandIndex);
			}
			else if (m_composeMode == ComposeMode::ReassignValue && m_reassignEditExpr != nullptr)
			{
				// Clears the widened assignment to a blank statement. No reference guard: an assignment declares nothing.
				DSLCodeLine& line = *m_reassignEditExpr->line;
				cancelCompose();
				clearLineToBlankStatement(line);
			}
			else if (m_composeMode == ComposeMode::ReassignValue && m_reassignTarget != nullptr)
			{
				const oc::string root = oc::get<DSLSymbol::VariableDeclaration>(m_reassignTarget->data).name;
				enterCompose(ComposeMode::ReassignOp,
					(m_reassignMemberPath.empty() ? root : root + "." + joinedMemberPath(m_reassignMemberPath)) + " ");
			}
			else if (m_composeMode == ComposeMode::ReturnValue && m_flowEditLine != nullptr
				&& !isProtectedBottomReturn(m_flowEditLine))
			{
				// Removes the line. A non-Void function's bottom return is excluded here and falls through to a plain cancel.
				DSLCodeLine& line = *m_flowEditLine;
				cancelCompose();
				deleteLine(line);
			}
			else if (m_composeMode == ComposeMode::ConditionRight)
			{
				// Steps back to re-pick the comparator, keeping the left side.
				enterCompose(ComposeMode::ConditionOp, stagedConditionPrefix() + chainDisplayText(m_conditionLeftChain) + " ");
			}
			else if (m_composeMode == ComposeMode::ConditionLeft && !m_logicalTerms.empty())
			{
				// Pops the previous logical term back open: a comparison reopens at its right side.
				const PendingLogicalTerm last = m_logicalTerms.back();
				m_logicalTerms.pop_back();
				m_logicalOps.pop_back();
				if (last.isComparison)
				{
					m_conditionLeftChain = last.left;
					m_conditionOp = last.comparator;
					enterCompose(ComposeMode::ConditionRight, "");
					restoreChainIntoCompose(last.right);
				}
				else
				{
					enterCompose(ComposeMode::ConditionLeft, "");
					restoreChainIntoCompose(last.left);
				}
				refreshCandidates();
			}
			else if (m_composeMode == ComposeMode::ConditionLeft && m_flowEditLine != nullptr)
			{
				// Removes the wrapper under the keyword's own Backspace rules. A failing guard leaves the flow at this stage.
				DSLSymbol* head = m_flowEditLine->head();
				if (head != nullptr && head->type == ST::FlowControl)
				{
					if (oc::get<DSLSymbol::FlowControl>(head->data).control == DSLFlowControl::ElseIf)
					{
						if (isBlockBodyEmpty(head))
						{
							DSLCodeLine& line = *m_flowEditLine;
							cancelCompose();
							deleteLine(line);
						}
					}
					else if (attachedElseChainEmpty(head))
					{
						cancelCompose();
						deleteBlockKeepBody(head);
					}
				}
			}
			else if (m_composeMode == ComposeMode::ForVarValue)
			{
				enterCompose(ComposeMode::ForVarName, "for " + oc::string(dslTypeName(m_forVarType)) + " ", m_forVarName);
			}
			else if (m_composeMode == ComposeMode::ForEachSource)
			{
				enterCompose(ComposeMode::ForEachName,
					"foreach " + oc::string(dslTypeName(m_forEachElementType)) + " ", m_forEachElementName);
			}
			else if (m_composeMode == ComposeMode::IfExistKey)
			{
				// The key stage exists only for a container with a key type, so the container is re-picked first.
				enterChainStage(ComposeMode::IfExistSource, &m_ifExistContainerChain);
			}
			else if (m_composeMode == ComposeMode::IfExistSource)
			{
				enterCompose(ComposeMode::IfExistName,
					ifExistTypeStagePrefix() + dslTypeName(m_ifExistType) + " ", m_ifExistName);
			}
			else if (m_composeMode == ComposeMode::ForConditionLeft)
			{
				enterChainStage(ComposeMode::ForVarValue, &m_forVarInitChain);
			}
			else if (m_composeMode == ComposeMode::ForConditionValue)
			{
				enterCompose(ComposeMode::ForConditionOp, forVarDeclPrefix() + ", " + chainDisplayText(m_forConditionLeftChain) + " ");
			}
			else if (m_composeMode == ComposeMode::ForIncrementValue)
			{
				enterCompose(ComposeMode::ForIncrementOp, forConditionPrefix() + ", " + m_forVarName + " ");
			}
			else if (m_composeMode == ComposeMode::CallArgValue)
			{
				// Steps back one whole argument, restored as a full chain.
				CallStage& stage = m_callStack.back();
				if (!stage.argChains.empty())
				{
					PendingExprChain prev = oc::move(stage.argChains.back());
					stage.argChains.pop_back();
					m_exprStack.assign(1, ExprFrame{});
					m_exprHasPendingGroup = false;
					enterCompose(ComposeMode::CallArgValue, "");
					// restoreChainIntoCompose sets the prefix itself. Recomputing it here would overwrite a member picker's lead-in.
					restoreChainIntoCompose(prev);
					refreshCandidates();
				}
				else if (stage.returnMode != ComposeMode::None)
				{
					// A call value with nothing confirmed pops its staging and resumes the suspended context.
					// A dot-call reopens its receiver's MemberSelect, since the bare method name would not re-resolve.
					CallStage popped = oc::move(m_callStack.back());
					m_callStack.pop_back();
					const ComposeMode back = popped.returnMode;
					m_exprStack = oc::move(popped.savedExprStack);
					m_exprPendingGroup = oc::move(popped.savedPendingGroup);
					m_exprHasPendingGroup = popped.savedHasPendingGroup;
					const oc::string name = oc::get<DSLSymbol::FunctionDeclaration>(popped.func->data).name;
					enterCompose(back, "", popped.receiver != nullptr ? oc::string() : name);
					m_composePrefix = chainLeadTextFor(back) + exprComposePrefixFromStack();
					refreshCandidates();
					if (popped.receiver != nullptr)
					{
						enterMemberSelect(popped.receiver);
						restoreMemberPath(popped.receiverPath);
						m_pendingWord = name;
						refreshCandidates();
					}
				}
				else if (m_flowEditLine != nullptr)
				{
					DSLCodeLine& line = *m_flowEditLine;
					cancelCompose();
					deleteLine(line);
				}
				else if (stage.receiver != nullptr)
				{
					DSLSymbol* receiver = stage.receiver;
					const oc::string receiverPath = stage.receiverPath;
					const oc::string name = oc::get<DSLSymbol::FunctionDeclaration>(stage.func->data).name;
					cancelCompose();
					enterCompose(ComposeMode::FilterCandidates, "");
					enterMemberSelect(receiver);
					restoreMemberPath(receiverPath);
					m_pendingWord = name;
					refreshCandidates();
				}
				else
				{
					cancelCompose();
				}
			}
			else
			{
				// Nothing typed yet: cancel, leaving the document untouched.
				cancelCompose();
			}

			if (isChainComposeMode())
			{
				// chainLeadTextFor, not exprBasePrefix: exprBasePrefixFor has no case for CallArgValue.
				m_composePrefix = chainLeadTextFor(m_composeMode) + exprComposePrefixFromStack();
				refreshCandidates();
			}
		}
		else if (m_composeMode == ComposeMode::ConditionOp)
		{
			if (m_conditionValueReturnMode != ComposeMode::None && m_logicalTerms.empty())
			{
				const ComposeMode back = m_conditionValueReturnMode;
				m_conditionValueReturnMode = ComposeMode::None;
				enterChainStage(back, &m_conditionLeftChain);
			}
			else
			{
				enterChainStage(ComposeMode::ConditionLeft, &m_conditionLeftChain);
			}
		}
		else if (m_composeMode == ComposeMode::FunctionParamName)
		{
			// Steps back to the type. The "ref" survives this step: the next Backspace drops it.
			enterCompose(ComposeMode::FunctionParamType, paramTypeStagePrefix());
		}
		else if (m_composeMode == ComposeMode::FunctionDeclareDone)
		{
			// Reopens the list at a fresh parameter slot, so no "ref" carries into it.
			m_pendingParamRef = false;
			enterCompose(ComposeMode::FunctionParamType, paramTypeStagePrefix());
		}
		else if (m_composeMode == ComposeMode::FunctionDeclareReturnType)
		{
			enterCompose(ComposeMode::FunctionDeclareDone, functionDeclarePrefix() + ")");
		}
		else if (m_composeMode == ComposeMode::FunctionParamType)
		{
			if (m_pendingParamRef)
			{
				// A picked "ref" takes its own Backspace first.
				m_pendingParamRef = false;
				enterCompose(ComposeMode::FunctionParamType, paramTypeStagePrefix());
			}
			else if (!m_pendingParamNames.empty())
			{
				const oc::string restoredName = m_pendingParamNames.back();
				m_pendingParamType = m_pendingParamTypes.back();
				m_pendingParamRef = m_pendingParamRefs.back();
				m_pendingParamNames.pop_back();
				m_pendingParamTypes.pop_back();
				m_pendingParamRefs.pop_back();
				enterCompose(ComposeMode::FunctionParamName, currentParamPrefix(), restoredName);
			}
			else
			{
				enterCompose(ComposeMode::FunctionDeclareName, "function ", m_pendingFunctionName);
			}
		}
		else if (m_composeMode == ComposeMode::ForVarName)
		{
			if (m_flowEditLine != nullptr)
			{
				// A re-edit keeps the loop variable's type, so past the name the next step removes the loop, only when its body is empty.
				DSLSymbol* head = m_flowEditLine->head();
				if (head != nullptr && isBlockBodyEmpty(head))
				{
					cancelCompose();
					deleteEmptyBlock(head);
				}
			}
			else
			{
				enterCompose(ComposeMode::ForVarType, "for ");
			}
		}
		else if (m_composeMode == ComposeMode::ForEachName || m_composeMode == ComposeMode::IfExistName)
			{
				const ComposeMode nameMode = m_composeMode;
				if (m_flowEditLine != nullptr)
				{
				// Same as ForVarName's re-edit case: the bound type is fixed on a re-edit, so past the name the
				// next step is removing the header itself, under its own keyword's Backspace rule (empty body,
				// and -- ifexist only -- an empty attached else).
				DSLSymbol* head = m_flowEditLine->head();
				if (head != nullptr && isBlockBodyEmpty(head) && attachedElseChainEmpty(head))
				{
					cancelCompose();
					deleteEmptyBlock(head);
				}
			}
			else if (nameMode == ComposeMode::ForEachName)
			{
				// Same shape as ForVarName's fresh-authoring case: nothing free-typed before this stage, so
				// reset to the type pick (the "ref" already picked survives -- the type stage's own Backspace
				// is what drops that, exactly as in a function's parameter list).
				enterCompose(ComposeMode::ForEachType, forEachTypeStagePrefix());
			}
			else
			{
				enterCompose(ComposeMode::IfExistType, ifExistTypeStagePrefix());
			}
		}
		else if (m_composeMode == ComposeMode::ForEachType || m_composeMode == ComposeMode::IfExistType)
		{
			// A picked "ref" takes its own Backspace first (its own keystroke put it there), and the stage
			// stays put awaiting a type -- with "ref" back in the list.
			const bool isForEach = m_composeMode == ComposeMode::ForEachType;
			if (isForEach ? m_forEachRef : m_ifExistRef)
			{
				(isForEach ? m_forEachRef : m_ifExistRef) = false;
				enterCompose(m_composeMode, isForEach ? forEachTypeStagePrefix() : ifExistTypeStagePrefix());
			}
			else
			{
				cancelCompose(); // nothing staged behind it -- the whole (untouched) statement flow abandons
			}
		}
		else if (m_composeMode == ComposeMode::ForVarValue)
		{
			// (Vector loop variables only -- scalar ForVarValue steps back inside the chain ladder above.)
			enterCompose(ComposeMode::ForVarName, "for " + oc::string(dslTypeName(m_forVarType)) + " ", m_forVarName);
		}
		else if (m_composeMode == ComposeMode::ForConditionOp)
		{
			enterChainStage(ComposeMode::ForConditionLeft, &m_forConditionLeftChain);
		}
		else if (m_composeMode == ComposeMode::ForIncrementOp)
		{
			enterChainStage(ComposeMode::ForConditionValue, &m_forConditionValueChain);
		}
		else if (m_composeMode == ComposeMode::CommentText)
		{
			// An existing comment line is deleted; a fresh one just cancels.
			const SyntaxSpan* span = currentSpan(m_formatted, m_cursorLine, m_cursorSpan);
			DSLCodeLine* commentLine = (span != nullptr && span->symbol != nullptr && span->symbol->type == ST::Comment)
				? span->symbol->line : nullptr;
			cancelCompose();
			if (commentLine != nullptr)
				deleteLine(*commentLine);
		}
		else if (m_composeMode == ComposeMode::ReassignOp && !m_reassignMemberPath.empty())
		{
			// A member target steps back into its MemberSelect with the last segment re-typed.
			DSLSymbol* root = m_reassignTarget;
			oc::vector<oc::string> path = m_reassignMemberPath;
			m_reassignTarget = nullptr;
			m_reassignMemberPath.clear();
			const oc::string last = path.back();
			path.pop_back();
			enterCompose(ComposeMode::FilterCandidates, "");
			enterMemberSelect(root);
			restoreMemberPath(joinedMemberPath(path));
			m_pendingWord = last;
			refreshCandidates();
		}
		else if (m_composeMode == ComposeMode::ReassignOp)
		{
			const oc::string name = (m_reassignTarget != nullptr)
				? oc::get<DSLSymbol::VariableDeclaration>(m_reassignTarget->data).name : oc::string();
			enterCompose(ComposeMode::FilterCandidates, "", name);
		}
		else if (m_composeMode == ComposeMode::FunctionDeclareName && m_flowEditLine != nullptr)
		{
			// With the name gone, the function goes only when its body is deletable and it is uncalled.
			DSLSymbol* head = m_flowEditLine->head();
			if (head != nullptr && isFunctionBodyDeletable(head) && !AutoCompleteRules::isFunctionReferenced(head, m_document.file))
			{
				cancelCompose();
				deleteEmptyBlock(head);
			}
		}
		else if (m_composeMode == ComposeMode::MemberSelect)
		{
			if (!m_memberPath.empty())
			{
				const oc::string segment = m_memberPath.back();
				m_memberPath.pop_back();
				DSLType type = declaredTypeOf(m_memberReceiver);
				for (const oc::string& walked : m_memberPath)
					type = resolveMemberType(type, walked);
				m_memberReceiverType = type;
				const oc::string prefix = m_composePrefix.substr(0, m_composePrefix.size() - segment.size() - 1);
				enterCompose(ComposeMode::MemberSelect, prefix, segment);
			}
			else
			{
				// Past the '.', returns to the stage the object was typed in, its name restored as typed text.
				DSLSymbol* receiver = m_memberReceiver;
				const ComposeMode back = m_memberReturnMode;
				const oc::string name = oc::get<DSLSymbol::VariableDeclaration>(receiver->data).name;
				const oc::string prefix = m_composePrefix.substr(0, m_composePrefix.size() - name.size() - 1);
				m_memberReceiver = nullptr;
				m_memberReturnMode = ComposeMode::None;
				enterCompose(back, prefix, name);
			}
		}
		else if (m_composeMode == ComposeMode::DeclareName && m_redeclareTarget != nullptr)
		{
			// With the name gone, the declaration line clears only when nothing references the variable.
			if (!AutoCompleteRules::isVariableReferenced(m_redeclareTarget, m_document.file))
			{
				DSLCodeLine& line = *m_redeclareTarget->line;
				cancelCompose(); // clears m_redeclareTarget -- the symbol it names is about to be destroyed
				clearLineToBlankStatement(line);
			}
		}
		else
		{
			// No staged flow has written to the document yet, so this always cancels cleanly.
			cancelCompose();
		}
		return;
	case SDL_SCANCODE_RETURN:
	case SDL_SCANCODE_KP_ENTER:
		if (composing)
		{
			const ComposeMode modeBefore = m_composeMode;
			const oc::string boxBefore = m_composePrefix + m_pendingWord;
			confirmCompose();
			// Nothing moved: say why instead of leaving a key press with no effect.
			if (m_composeMode == modeBefore && m_composePrefix + m_pendingWord == boxBefore)
				showError(m_composeMode == ComposeMode::FilterCandidates && m_pendingWord == "break"
					? "A break needs a loop around it."
					: m_composeMode == ComposeMode::FilterCandidates && m_pendingWord == "function"
					? "A function goes at the top level, outside any other function."
					: m_pendingWord.size() > 1 && m_pendingWord.front() == '-' && m_candidates.empty()
					? "A minus sign is only part of a number: write 0 - " + m_pendingWord.substr(1) + "."
					: hasCandidateList() && m_candidates.empty() && !m_pendingWord.empty()
					? "\"" + m_pendingWord + "\" matches nothing here."
					: !hasCandidateList() && !m_pendingWord.empty()
					? "\"" + m_pendingWord + "\" cannot be used: the name is taken or reserved."
					: "Not complete yet. " + composeHint());
		}
		else
			insertLineAfterCursor();
		return;
	case SDL_SCANCODE_ESCAPE:
		cancelCompose();
		return;
	default:
		break;
	}

	if (ctrl || alt)
		return; // a shortcut this panel does not have is not typing

	const char c = charFromKeycode(static_cast<int>(evt.key.key), shift);
	if (c == 0)
		return;

	// Free-text states come first: Space is content in a comment and in an open string literal.
	if (m_composeMode == ComposeMode::CommentText)
	{
		if (c != ' ' || !m_pendingWord.empty())
			m_pendingWord += c;
		return;
	}
	if (composing && !m_pendingWord.empty() && m_pendingWord.front() == '"'
		&& (m_pendingWord.size() == 1 || m_pendingWord.back() != '"'))
	{
		m_pendingWord += c;
		if (hasCandidateList())
			refreshCandidates();
		return;
	}

	// '(' after a typed, matched parameterized function starts its arguments. It goes through the confirm, so each mode
	// stages the call itself (a dot-call carries its receiver path there). Without typed text, '(' opens a group.
	if (c == '(' && composing && !m_pendingWord.empty() && hasCandidateList())
	{
		const Candidate* picked = selectedCandidate();
		if (picked != nullptr && isParameterizedFunction(*picked))
		{
			confirmCompose(/*allowCommit*/ false);
			return;
		}
	}

	// '.' over a typed, matched binding object enters its member list. Typed text only, so a stray '.' never resolves the default.
	if (c == '.' && composing && !m_pendingWord.empty() && hasCandidateList())
	{
		const Candidate* picked = selectedCandidate();
		if (picked != nullptr && picked->kind == Candidate::Kind::BindingObject)
		{
			enterMemberSelect(picked->refSymbol);
			return;
		}
		// A chainable variable dots into its members the same way. Only sidebar bindings arrive as Kind::BindingObject.
		if (picked != nullptr && (picked->kind == Candidate::Kind::Variable || picked->kind == Candidate::Kind::Reassign)
			&& picked->refSymbol != nullptr
			&& m_composeMode != ComposeMode::MemberSelect && dslIsChainableType(declaredTypeOf(picked->refSymbol)))
		{
			enterMemberSelect(picked->refSymbol);
			return;
		}
		// A chainable member matched mid-MemberSelect extends the chain.
		if (picked != nullptr && picked->kind == Candidate::Kind::Member
			&& m_composeMode == ComposeMode::MemberSelect && dslIsChainableType(picked->declareType))
		{
			m_memberPath.push_back(picked->label);
			m_memberReceiverType = picked->declareType;
			enterCompose(ComposeMode::MemberSelect, m_composePrefix + picked->label + ".");
			return;
		}
	}

	// '#' turns a statement slot into a comment line ("# ..."), committing on Enter like any statement.
	if (c == '#')
	{
		if (m_composeMode == ComposeMode::FilterCandidates && m_pendingWord.empty())
		{
			enterCompose(ComposeMode::CommentText, "# ");
			return;
		}
		if (!composing)
		{
			// A blank line only: over anything else the comment would replace the line, and with it whatever its
			// symbols declare, while other lines still refer to them.
			if (isBlankStatementLine(m_formatted[m_cursorLine]))
				enterCompose(ComposeMode::CommentText, "# ");
		}
		return;
	}

	// '"' opens a string literal in a value compose. The block above then takes every character up to the closing quote.
	if (c == '"')
	{
		if (!composing)
			beginCompose(); // a value span opens its in-place edit; a non-editable span leaves mode None
		if (m_pendingWord.empty() && isChainComposeMode())
		{
			m_pendingWord += c;
			if (hasCandidateList())
				refreshCandidates();
		}
		return;
	}

	if (c == ' ')
	{
		if (forSeedFresh)
		{
			m_forSeedFresh = true; // the space after the for-loop's ',': the seed has not been answered yet
			return;
		}
		// A keyword typed out of habit ("in", "at", "return") is dropped from the box.
		if (((m_composeMode == ComposeMode::ForEachSource || m_composeMode == ComposeMode::IfExistSource) && m_pendingWord == "in")
			|| (m_composeMode == ComposeMode::IfExistKey && m_pendingWord == "at")
			|| (m_composeMode == ComposeMode::ReturnValue && m_pendingWord == "return"))
		{
			m_pendingWord.clear();
			refreshCandidates();
			return;
		}
		// A space never accepts the highlighted default. Tab does.
		if (hasCandidateList() && m_pendingWord.empty() && !m_candidateNavigated && !m_candidates.empty())
			return;
		// Space advances a stage within the line and never commits it, so a stray space cannot cut the line short.
		confirmCompose(/*allowCommit*/ false);
		return;
	}

	// A string or group typed right after the assignment operator takes the highlighted operator.
	if (m_composeMode == ComposeMode::ReassignOp && (c == '"' || c == '('))
		confirmCompose();

	// The '=' after a declaration's name belongs to the box, so it only advances the stage.
	if (c == '=' && (m_composeMode == ComposeMode::DeclareName || m_composeMode == ComposeMode::ForVarName) && !m_pendingWord.empty())
	{
		confirmCompose(/*allowCommit*/ false);
		return;
	}

	// An assignment operator typed over a matched writable member starts the ReassignOp stage, as for a plain variable.
	if (m_composeMode == ComposeMode::MemberSelect && m_memberReturnMode == ComposeMode::FilterCandidates
		&& isAssignOperatorChar(c) && !m_pendingWord.empty())
	{
		const Candidate* picked = selectedCandidate();
		if (picked != nullptr && picked->kind == Candidate::Kind::Member && picked->memberWritable)
		{
			beginMemberReassign(*picked, oc::string(1, c));
			return;
		}
	}

	// An operator or separator on an empty term is scaffolding, not a choice: only Tab and Enter accept the highlighted default.
	if (isChainComposeMode() && (isOperatorChar(c) || c == ',' || c == ')') && m_pendingWord.empty() && !m_candidateNavigated
		&& !m_exprHasPendingGroup && m_exprStack.back().terms.size() == m_exprStack.back().ops.size()
		&& !(m_composeMode == ComposeMode::CallArgValue && c == ')' && m_callStack.back().argChains.size()
			>= oc::get<DSLSymbol::FunctionDeclaration>(m_callStack.back().func->data).parameterVarDeclarations.size())
		&& !(c == ')' && m_exprStack.size() > 1))
	{
		if (c == ')' && m_composeMode == ComposeMode::CallArgValue)
			showError("This call needs a value here.");
		return;
	}
	if (m_composeMode == ComposeMode::MemberSelect && (c == ',' || c == ')') && m_pendingWord.empty())
		return;

	// Parentheses around one comparison ("if (a > 0)") carry nothing a chain term could: the comparator drops them.
	if (m_composeMode == ComposeMode::ConditionLeft && isOperatorChar(c) && m_exprStack.size() == 2 && m_exprStack[0].terms.empty())
	{
		ExprFrame inner = oc::move(m_exprStack.back());
		m_exprStack.pop_back();
		m_exprStack.back() = oc::move(inner);
	}

	// In a parameter list ')' closes the list, finalizing a named parameter first, and ',' starts the next parameter.
	// Neither is a compose character, so both are handled here instead of falling into the filter below.
	if (m_composeMode == ComposeMode::FunctionDeclareName && c == '(')
	{
		// '(' after the function name starts the parameter list, as Space or Enter does.
		confirmCompose();
		return;
	}
	if (m_composeMode == ComposeMode::FunctionParamType && c == ')')
	{
		enterCompose(ComposeMode::FunctionDeclareDone, functionDeclarePrefix() + ")");
		return;
	}
	if (m_composeMode == ComposeMode::FunctionDeclareDone)
	{
		if (c == '-')
		{
			// '-' opens the return type. A function whose result is used by a call cannot change it, so the stage stays closed.
			if (m_flowEditLine == nullptr || m_flowEditLine->head() == nullptr
				|| !AutoCompleteRules::isFunctionResultUsed(m_flowEditLine->head(), m_document.file))
				enterCompose(ComposeMode::FunctionDeclareReturnType, functionDeclarePrefix() + ") -> ");
		}
		return;
	}
	if (m_composeMode == ComposeMode::FunctionParamName)
	{
		if (c == ',')
		{
			if (m_pendingWord.empty() || isPendingParamNameTaken(m_pendingWord))
				return; // need a valid, non-duplicate name before starting the next parameter
			m_pendingParamTypes.push_back(m_pendingParamType);
			m_pendingParamNames.push_back(m_pendingWord);
			m_pendingParamRefs.push_back(m_pendingParamRef);
			m_pendingParamRef = false; // a FRESH parameter starts by-value; "ref" is picked per parameter
			enterCompose(ComposeMode::FunctionParamType, paramTypeStagePrefix());
			return;
		}
		if (c == ')')
		{
			if (!m_pendingWord.empty())
			{
				if (isPendingParamNameTaken(m_pendingWord))
					return;
				m_pendingParamTypes.push_back(m_pendingParamType);
				m_pendingParamNames.push_back(m_pendingWord);
				m_pendingParamRefs.push_back(m_pendingParamRef);
				m_pendingWord.clear();
			}
			enterCompose(ComposeMode::FunctionDeclareDone, functionDeclarePrefix() + ")");
			return;
		}
	}

	// '&' or '|' chains another condition term. At ConditionRight the comparison commits as a term; at ConditionLeft
	// a bool pick chains bare. The flow loops back to ConditionLeft. The second '&' of "&&" is ignored.
	if ((m_composeMode == ComposeMode::ConditionRight || m_composeMode == ComposeMode::ConditionLeft)
		&& (c == '&' || c == '|'))
	{
		const bool chainInput = !m_pendingWord.empty() || m_exprHasPendingGroup
			|| (!m_exprStack.empty() && !m_exprStack[0].terms.empty());
		if (!chainInput)
			return;
		const DSLOperator logicalOp = (c == '&') ? DSLOperator::And : DSLOperator::Or;
		if (m_composeMode == ComposeMode::ConditionRight)
		{
			PendingExprChain right;
			if (captureComposedChain(right))
			{
				m_logicalTerms.push_back(PendingLogicalTerm{ true, m_conditionLeftChain, m_conditionOp, right });
				m_logicalOps.push_back(logicalOp);
				enterChainStage(ComposeMode::ConditionLeft);
			}
		}
		else if (composedChainPeekType() == DSLType::Bool) // type-checked BEFORE capturing -- a refusal must not consume
		{
			PendingExprChain bare;
			if (captureComposedChain(bare))
			{
				m_logicalTerms.push_back(PendingLogicalTerm{ false, bare, DSLOperator::Equal, PendingExprChain{} });
				m_logicalOps.push_back(logicalOp);
				enterChainStage(ComposeMode::ConditionLeft);
			}
		}
		return;
	}

	// An assignment operator typed over a matched Reassign candidate starts a reassignment with that operator. Space authors a plain '='.
	if (m_composeMode == ComposeMode::FilterCandidates && isAssignOperatorChar(c))
	{
		const Candidate* picked = selectedCandidate();
		if (picked != nullptr && picked->kind == Candidate::Kind::Reassign)
		{
			m_reassignTarget = picked->refSymbol;
			m_reassignOp = DSLOperator::Assign;
			enterCompose(ComposeMode::ReassignOp, picked->label + " ", oc::string(1, c));
			return;
		}
	}

	// A comparison character after a condition's first operand resolves it and opens the comparator stage. ConditionLeft
	// advances directly, not through confirmCompose, whose bool pick would commit. A refused resolve drops the key.
	if ((m_composeMode == ComposeMode::ConditionLeft || m_composeMode == ComposeMode::ForConditionLeft) && isOperatorChar(c))
	{
		// The left side (a possibly compound chain) resolves here. A capture that refuses drops the key.
		PendingExprChain left;
		if (captureComposedChain(left))
		{
			if (m_composeMode == ComposeMode::ConditionLeft)
			{
				m_conditionLeftChain = left;
				enterCompose(ComposeMode::ConditionOp,
					stagedConditionPrefix() + chainDisplayText(left) + " ", oc::string(1, c));
			}
			else
			{
				m_forConditionLeftChain = left;
				enterCompose(ComposeMode::ForConditionOp,
					forVarDeclPrefix() + ", " + chainDisplayText(left) + " ", oc::string(1, c));
			}
		}
		return;
	}
	if (m_composeMode == ComposeMode::ForVarValue && isOperatorChar(c))
	{
		// The init clause resolves, and the condition opens with the loop variable as its left side.
		PendingExprChain init;
		if (!captureComposedChain(init))
			return;
		m_forVarInitChain = init;
		m_forConditionLeftChain = loopVarSeedChain();
		enterCompose(ComposeMode::ForConditionOp,
			forVarDeclPrefix() + ", " + chainDisplayText(m_forConditionLeftChain) + " ", oc::string(1, c));
		return;
	}

	// A ',' or ')' targets the stage the value belongs to. While a member chain is dotted, that is the suspended stage.
	const ComposeMode valueStageMode = (m_composeMode == ComposeMode::MemberSelect && m_memberReturnMode != ComposeMode::None)
		? m_memberReturnMode : m_composeMode;

	// ',' after a for-loop clause's value confirms it and advances to the next clause. A refused confirm drops the keystroke.
	if ((valueStageMode == ComposeMode::ForVarValue || valueStageMode == ComposeMode::ForConditionValue) && c == ',')
	{
		confirmCompose();
		return;
	}

	// In a call's argument list, ',' or ')' at the outermost level of the argument confirms it. Inside an open
	// inner paren they fall through to the chain handling below.
	if (valueStageMode == ComposeMode::CallArgValue && (c == ',' || c == ')') && m_exprStack.size() == 1)
	{
		// ',' advances to the next argument and ')' closes the call. A variadic callee needs ')' to end the list.
		confirmCompose(/*allowCommit*/ c == ')');
		return;
	}

	// Not composing: a typed operator over a committed operator span replaces it when the class matches. An arithmetic
	// operator over a numeric value inserts a term after it.
	if (!composing)
	{
		const SyntaxSpan* span = currentSpan(m_formatted, m_cursorLine, m_cursorSpan);
		if (span != nullptr && span->symbol != nullptr)
		{
			// ')' on the last operand of a group selects the group's own ')' span, so an operator continues the chain after it.
			if (c == ')' && span->slot.kind == SlotRef::Kind::ExpressionOperand)
			{
				const DSLSymbol::Expression& parentChain = oc::get<DSLSymbol::Expression>(span->slot.parent->data);
				if (parentChain.grouped && span->slot.argIndex == static_cast<int>(parentChain.operands.size()) - 1)
				{
					m_pendingSelectTarget = span->slot.parent;
					m_pendingSelectGroupClose = true;
					return;
				}
			}
			if (span->operatorIndex >= 0 && span->symbol->type == ST::Expression)
			{
				const DSLOperator current = oc::get<DSLSymbol::Expression>(span->symbol->data).operators[span->operatorIndex];
				const bool classChar = dslIsComparisonOperator(current) ? isOperatorChar(c)
					: dslIsAssignOperator(current) ? isAssignOperatorChar(c)
					: dslIsLogicalOperator(current) ? (c == '&' || c == '|')
					: isArithmeticOperatorChar(c);
				if (classChar)
				{
					m_replaceOpExpr = span->symbol;
					m_replaceOpIndex = span->operatorIndex;
					enterCompose(ComposeMode::ReplaceOperator, "", oc::string(1, c));
					return;
				}
			}
			else if (c == '-' && span->slot.kind == SlotRef::Kind::FunctionReturnType)
			{
				// '-' on a header's return-type span starts the "-> type" pick. The '-' itself is not typed text.
				beginCompose();
				return;
			}
			else if (isArithmeticOperatorChar(c)
				&& (span->slot.kind == SlotRef::Kind::FlowControlCondition || span->slot.kind == SlotRef::Kind::CallArgumentValue
					|| span->slot.kind == SlotRef::Kind::VariableDeclarationInitialValue || span->slot.kind == SlotRef::Kind::ExpressionOperand))
			{
				// Only Int and Float slots take it. Other keys fall through and are dropped by the filters below.
				const DSLType type = AutoCompleteRules::expectedTypeForSlot(span->slot, m_document.file);
				if (type == DSLType::Int || type == DSLType::Float)
				{
					const SyntaxLine& syntaxLine = m_formatted[m_cursorLine];
					const oc::string anchorText = syntaxLine.text.substr(span->startCol, span->endCol - span->startCol);
					beginEditExprInsert(*span, arithmeticOperatorFromChar(c), anchorText);
					return;
				}
			}
		}
	}

	// Composing a value chain: '(' opens a group at the start of a term, ')' closes the innermost open group, and
	// +-*/% commit the current term. m_composePrefix is always rebuilt from m_exprStack, never patched by hand.
	if (isChainComposeMode())
	{
		// A matched parameterized function opens argument staging for '(', an operator or ')' before it acts as a term.
		if ((c == '(' || c == ')' || isArithmeticOperatorChar(c)) && tryBeginValueCallStaging())
			return;

		// A comparator over a bool value makes the value a comparison's left operand. Whole value only, never inside a group.
		// The condition stages handle their own comparators, so their types read as Void here.
		DSLType composedType = (m_composeMode == ComposeMode::DeclareValue) ? m_pendingDeclareType
			: (m_composeMode == ComposeMode::ReassignValue) ? reassignTargetType()
			: (m_composeMode == ComposeMode::EditExpr) ? m_editValueType
			: DSLType::Void;
		if (m_composeMode == ComposeMode::ReturnValue)
		{
			const SyntaxSpan* span = currentSpan(m_formatted, m_cursorLine, m_cursorSpan);
			if (span != nullptr && span->slot.line != nullptr)
				composedType = AutoCompleteRules::enclosingFunctionReturnType(*span->slot.line, m_document.file);
		}
		if (isOperatorChar(c) && composedType == DSLType::Bool)
		{
			// The composed chain becomes the comparison's left side. The comparator stage opens with the typed character.
			PendingExprChain left;
			if (captureComposedChain(left))
			{
				m_conditionValueReturnMode = m_composeMode;
				m_conditionLeftChain = left;
				m_logicalTerms.clear();
				m_logicalOps.clear();
				enterCompose(ComposeMode::ConditionOp,
					stagedConditionPrefix() + chainDisplayText(left) + " ", oc::string(1, c));
			}
			return;
		}

		// '&' or '|' over a composed bool chain starts a logical chain with it as the first term.
		if ((c == '&' || c == '|') && composedType == DSLType::Bool
			&& composedChainPeekType() == DSLType::Bool) // checked BEFORE capturing -- a refusal must not consume
		{
			PendingExprChain bare;
			if (captureComposedChain(bare))
			{
				m_conditionValueReturnMode = m_composeMode;
				m_logicalTerms.assign(1, PendingLogicalTerm{ false, bare, DSLOperator::Equal, PendingExprChain{} });
				m_logicalOps.assign(1, (c == '&') ? DSLOperator::And : DSLOperator::Or);
				enterChainStage(ComposeMode::ConditionLeft);
			}
			return;
		}

		// A leading '-' on an empty term is a negative literal.
		if (c == '-' && m_pendingWord.empty() && !m_exprHasPendingGroup && !m_candidateNavigated)
		{
			m_pendingWord += c;
			refreshCandidates();
			return;
		}

		// The term an operator or ')' acts on: a just-closed group, or the matched candidate. An untouched default never counts.
		const bool haveTerm = m_exprHasPendingGroup
			|| (selectedCandidate() != nullptr && (!m_pendingWord.empty() || m_candidateNavigated));
		auto takeCurrentTerm = [&]() -> PendingExprTerm
		{
			if (m_exprHasPendingGroup)
			{
				m_exprHasPendingGroup = false;
				return oc::move(m_exprPendingGroup);
			}
			return PendingExprTerm{ false, *selectedCandidate(), {}, {} };
		};

		if (isArithmeticOperatorChar(c) && haveTerm)
		{
			m_exprStack.back().terms.push_back(takeCurrentTerm());
			m_exprStack.back().ops.push_back(arithmeticOperatorFromChar(c));
			m_pendingWord.clear();
			m_composePrefix = exprBasePrefix() + exprComposePrefixFromStack();
			refreshCandidates();
			return;
		}
		if (c == ')' && m_exprStack.size() > 1 && haveTerm)
		{
			m_exprStack.back().terms.push_back(takeCurrentTerm());
			ExprFrame closed = oc::move(m_exprStack.back());
			m_exprStack.pop_back();
			m_exprPendingGroup = PendingExprTerm{ true, Candidate{}, oc::move(closed.terms), oc::move(closed.ops) };
			m_exprHasPendingGroup = true;
			m_pendingWord.clear();
			m_candidates.clear(); // no list until an operator continues the chain
			m_composePrefix = exprBasePrefix() + exprComposePrefixFromStack();
			return;
		}
		if (c == '(' && m_pendingWord.empty() && !m_exprHasPendingGroup)
		{
			m_exprStack.push_back(ExprFrame{});
			m_candidates.clear();
			m_composePrefix = exprBasePrefix() + exprComposePrefixFromStack();
			refreshCandidates();
			return;
		}
		if (m_exprHasPendingGroup)
			return; // after a group resolves, only an operator or ')' applies
	}

	// A rename is identifier-only, and only beginCompose() sets that mode. On the first keystroke, peek at the selection
	// so this key follows the same rule.
	bool willBeRename = false;
	if (!composing)
	{
		const SyntaxSpan* peekSpan = currentSpan(m_formatted, m_cursorLine, m_cursorSpan);
		willBeRename = peekSpan != nullptr && peekSpan->symbol != nullptr
			&& (peekSpan->symbol->type == ST::VariableDeclaration
				|| (peekSpan->symbol->type == ST::FunctionDeclaration && peekSpan->slot.kind == SlotRef::Kind::LineHead));
	}

	// ConditionOp and the For* modes are only entered via a confirm, so they need no peek.
	if (m_composeMode == ComposeMode::ConditionOp || m_composeMode == ComposeMode::ForConditionOp)
	{
		if (!isOperatorChar(c))
		{
			// A non-comparator after typed operator text commits the comparator and starts the right side. An empty box refuses.
			if (m_pendingWord.empty())
				return;
			confirmCompose();
			if ((m_composeMode == ComposeMode::ConditionRight || m_composeMode == ComposeMode::ForConditionValue)
				&& isComposeChar(c))
			{
				m_pendingWord += c;
				refreshCandidates();
			}
			return;
		}
	}
	else if (m_composeMode == ComposeMode::ForIncrementOp)
	{
		if (!isAssignOperatorChar(c))
		{
			// An operator typed over the increment's value confirms it. Then the next character starts the step.
			if (m_pendingWord.empty())
				return;
			confirmCompose();
			if (m_composeMode == ComposeMode::ForIncrementValue && isComposeChar(c))
			{
				m_pendingWord += c;
				refreshCandidates();
			}
			return;
		}
	}
	else if (m_composeMode == ComposeMode::ReassignOp)
	{
		if (!isAssignOperatorChar(c))
		{
			// A value character after the operator confirms the operator and starts the value.
			confirmCompose();
			if (m_composeMode == ComposeMode::ReassignValue && isComposeChar(c))
			{
				m_pendingWord += c;
				refreshCandidates();
			}
			return;
		}
	}
	else if (m_composeMode == ComposeMode::ReplaceOperator)
	{
		if (!isArithmeticOperatorChar(c) && !isOperatorChar(c) && c != '&' && c != '|')
			return; // any operator character
	}
	else if (m_composeMode == ComposeMode::DeclareName || m_composeMode == ComposeMode::Rename || willBeRename
		|| m_composeMode == ComposeMode::FunctionDeclareName || m_composeMode == ComposeMode::FunctionParamName
		|| m_composeMode == ComposeMode::ForVarName || m_composeMode == ComposeMode::ForEachName
		|| m_composeMode == ComposeMode::IfExistName)
	{
		if (!isIdentifierChar(c, m_pendingWord.empty()))
		{
			setNotice("'" + oc::string(1, c) + "' cannot be part of a name.");
			return; // no leading digit or '.'
		}
	}
	else if (!isComposeChar(c))
	{
		// Scaffolding the box already shows is typed by habit, so it gets no notice.
		if (c != '=' && c != ',' && c != ')' && c != '>')
			setNotice("'" + oc::string(1, c) + "' means nothing at this position. " + composeHint());
		return;
	}

	if (!composing)
		beginCompose();
	if (m_composeMode != ComposeMode::None)
	{
		if (!m_pendingWord.empty() && m_pendingWord.front() == '"')
			return; // a closed string literal takes no more characters
		if (forSeedFresh && m_composeMode == ComposeMode::ForConditionLeft)
			m_pendingWord.clear(); // the typed key answers the seed, which was only a suggestion
		m_pendingWord += c;
		if (hasCandidateList())
			refreshCandidates();
	}
}

// The declaration a symbol refers to: itself for a declaration, the target of a reference or call. nullptr for anything else.
DSLSymbol* ScriptEditor::referenceHighlightTarget(DSLSymbol* symbol) const
{
	if (symbol == nullptr)
		return nullptr;
	switch (symbol->type)
	{
	case ST::VariableDeclaration:
	case ST::FunctionDeclaration:
		return symbol;
	case ST::VariableReference:
		return oc::get<DSLSymbol::VariableReference>(symbol->data).declaration;
	case ST::FunctionCall:
		return oc::get<DSLSymbol::FunctionCall>(symbol->data).functionSymbol;
	default:
		return nullptr;
	}
}

namespace
{
	// ---- Syntax palette ----
	constexpr ImVec4 kColFlowKeyword{ 0.773f, 0.525f, 0.753f, 1.0f };
	constexpr ImVec4 kColDeclKeyword{ 0.337f, 0.612f, 0.839f, 1.0f };
	constexpr ImVec4 kColType{ 0.306f, 0.788f, 0.690f, 1.0f };
	constexpr ImVec4 kColFunction{ 0.863f, 0.863f, 0.667f, 1.0f };
	constexpr ImVec4 kColVariable{ 0.612f, 0.863f, 0.996f, 1.0f };
	constexpr ImVec4 kColNumber{ 0.710f, 0.808f, 0.659f, 1.0f };
	constexpr ImVec4 kColString{ 0.808f, 0.569f, 0.471f, 1.0f };
	constexpr ImVec4 kColComment{ 0.416f, 0.600f, 0.333f, 1.0f };
	constexpr ImVec4 kColPunct{ 0.65f, 0.65f, 0.65f, 1.0f };
	constexpr ImVec4 kColPlaceholder{ 0.48f, 0.48f, 0.48f, 1.0f };

	// An `end` line's span points at its block header, so `syntheticEnd` forces the flow keyword color.
	ImVec4 syntaxSpanColor(const SyntaxSpan& span, bool syntheticEnd)
	{
		if (syntheticEnd || span.symbol == nullptr)
			return syntheticEnd ? kColFlowKeyword : kColPunct;
		switch (span.symbol->type)
		{
		case ST::FlowControl:
			return kColFlowKeyword;
		case ST::TypeDeclaration:
			return kColType;
		case ST::FunctionDeclaration:
			return span.slot.kind == SlotRef::Kind::FunctionReturnType ? kColType : kColFunction;
		case ST::FunctionCall:
			return kColFunction;
		case ST::VariableDeclaration:
		case ST::VariableReference:
		case ST::MemberAccess:
			return kColVariable;
		case ST::Constant:
		{
			const DSLType type = oc::get<DSLSymbol::Constant>(span.symbol->data).type;
			return type == DSLType::String ? kColString : type == DSLType::Bool ? kColDeclKeyword : kColNumber;
		}
		case ST::Expression: // operator spans and a group's ')'
			return kColPunct;
		case ST::Comment:
			return kColComment;
		case ST::Placeholder:
			return kColPlaceholder;
		default:
			return kColPunct;
		}
	}

	// One colored run on the current line. Runs chain with SameLine(0, 0); column math elsewhere stays character-based.
	void drawPiece(const char* begin, const char* end, const ImVec4& color, bool& firstPiece)
	{
		if (begin >= end)
			return;
		if (!firstPiece)
			ImGui::SameLine(0.0f, 0.0f);
		firstPiece = false;
		ImGui::PushStyleColor(ImGuiCol_Text, color);
		ImGui::TextUnformatted(begin, end);
		ImGui::PopStyleColor();
	}

	// Unspanned glue is punctuation, except the words "function" and "ref" in it, which take the keyword color.
	void drawGlue(const char* begin, const char* end, bool& firstPiece)
	{
		const char* p = begin;
		while (p < end)
		{
			if (std::isalpha(static_cast<unsigned char>(*p)))
			{
				const char* wordEnd = p;
				while (wordEnd < end && std::isalpha(static_cast<unsigned char>(*wordEnd)))
					++wordEnd;
				const oc::string_view word(p, size_t(wordEnd - p)); // eastl::string_view takes (ptr, size), not a pair of pointers
				drawPiece(p, wordEnd, (word == "function" || word == "ref") ? kColDeclKeyword : kColPunct, firstPiece);
				p = wordEnd;
			}
			else
			{
				const char* runEnd = p;
				while (runEnd < end && !std::isalpha(static_cast<unsigned char>(*runEnd)))
					++runEnd;
				drawPiece(p, runEnd, kColPunct, firstPiece);
				p = runEnd;
			}
		}
	}

	// Colors the column range [fromCol, toCol). Always emits one item, so the ImGui line advances.
	void drawHighlightedRange(const SyntaxLine& line, int fromCol, int toCol, bool& firstPiece)
	{
		const bool syntheticEnd = (line.sourceLine == nullptr);
		const char* text = line.text.data();
		int cursor = fromCol;
		for (const SyntaxSpan& span : line.spans)
		{
			if (span.endCol <= fromCol)
				continue;
			if (span.startCol >= toCol)
				break;
			const int glueEnd = oc::clamp(span.startCol, fromCol, toCol);
			if (glueEnd > cursor)
				drawGlue(text + cursor, text + glueEnd, firstPiece);
			const int pieceBegin = oc::max(span.startCol, fromCol);
			const int pieceEnd = oc::min(span.endCol, toCol);
			drawPiece(text + pieceBegin, text + pieceEnd, syntaxSpanColor(span, syntheticEnd), firstPiece);
			cursor = oc::max(cursor, pieceEnd);
		}
		if (toCol > cursor)
			drawGlue(text + cursor, text + toCol, firstPiece);
		if (firstPiece)
		{
			ImGui::TextUnformatted(""); // empty range (blank line / empty side of a compose) -- still an item
			firstPiece = false;
		}
	}
}

void ScriptEditor::renderTextArea()
{
	ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * m_fontScale);
	m_lineHeight = ImGui::GetTextLineHeightWithSpacing();

	ImVec2 avail = ImGui::GetContentRegionAvail();
	avail.y -= ImGui::GetFrameHeightWithSpacing(); // the status line below
	// NoMove: a drag here selects or moves lines, and must never reach the window behind it.
	ImGui::BeginChild("##se_view", avail, ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoMove);

	ImGuiIO& io = ImGui::GetIO();
	if (ImGui::IsWindowHovered() && io.KeyCtrl && io.MouseWheel != 0.0f)
	{
		m_fontScale = oc::clamp(m_fontScale + io.MouseWheel * 0.1f, 0.3f, 4.0f);
		io.MouseWheel = 0.0f;
	}

	const ImVec2 origin = ImGui::GetCursorScreenPos();
	m_textOriginX = origin.x;
	m_textOriginY = origin.y;

	ImDrawList* drawList = ImGui::GetWindowDrawList();

	const bool composing = m_composeMode != ComposeMode::None;

	// Other occurrences of the selected variable or function, outlined. Off while composing: the identity may change.
	DSLSymbol* highlightTarget = nullptr;
	if (!composing)
	{
		const SyntaxSpan* selectedSpan = currentSpan(m_formatted, m_cursorLine, m_cursorSpan);
		if (selectedSpan != nullptr)
			highlightTarget = referenceHighlightTarget(selectedSpan->symbol);
	}

	// Measured once per frame, not per line.
	const float indentUnitWidth = ImGui::CalcTextSize("    ").x;

	int selectedFirst = 0, selectedLast = -1;
	if (hasLineSelection() && !m_formatted.empty())
		selectedLineRange(selectedFirst, selectedLast);

	for (int i = 0; i < static_cast<int>(m_formatted.size()); ++i)
	{
		const SyntaxLine& line = m_formatted[i];
		const ImVec2 lineOrigin = ImGui::GetCursorScreenPos();
		const float indent = static_cast<float>(line.scopeLevel) * indentUnitWidth;
		if (i >= selectedFirst && i <= selectedLast)
			drawList->AddRectFilled(lineOrigin, ImVec2(lineOrigin.x + oc::max(avail.x, ImGui::GetContentRegionAvail().x), lineOrigin.y + m_lineHeight),
				ImGui::GetColorU32(ImVec4(0.26f, 0.45f, 0.75f, 0.35f)));
		ImGui::Dummy(ImVec2(indent, 0.0f));
		ImGui::SameLine(0.0f, 0.0f);

		if (highlightTarget != nullptr)
		{
			for (int s = 0; s < static_cast<int>(line.spans.size()); ++s)
			{
				if (i == m_cursorLine && s == m_cursorSpan)
					continue; // the cursor's span has its own highlight
				const SyntaxSpan& hspan = line.spans[s];
				if (referenceHighlightTarget(hspan.symbol) != highlightTarget)
					continue;
				const float startX = ImGui::CalcTextSize(line.text.data(), line.text.data() + hspan.startCol).x;
				const float endX = ImGui::CalcTextSize(line.text.data(), line.text.data() + hspan.endCol).x;
				const ImVec2 rectMin(lineOrigin.x + indent + startX, lineOrigin.y);
				const ImVec2 rectMax(lineOrigin.x + indent + oc::max(endX, startX + 6.0f), lineOrigin.y + ImGui::GetTextLineHeight());
				drawList->AddRect(rectMin, rectMax, ImGui::GetColorU32(ImVec4(0.30f, 0.70f, 1.0f, 0.85f)));
			}
		}

		const bool isCursorLine = (i == m_cursorLine) && !line.spans.empty();
		if (isCursorLine)
		{
			const int spanIdx = oc::clamp(m_cursorSpan, 0, static_cast<int>(line.spans.size()) - 1);
			const SyntaxSpan& span = line.spans[spanIdx];
			// A re-declare or widened reassignment composes the whole line; a reopened group covers its "(...)" columns.
			const bool wholeLineCompose = composing
				&& (m_redeclareTarget != nullptr || m_reassignEditExpr != nullptr || m_flowEditLine != nullptr);
			const bool coverCompose = composing && !wholeLineCompose && m_composeCoverStart >= 0;
			const int selStart = wholeLineCompose ? 0 : coverCompose ? m_composeCoverStart : span.startCol;
			const int selEnd = wholeLineCompose ? static_cast<int>(line.text.size()) : coverCompose ? m_composeCoverEnd : span.endCol;
			const float preWidth = ImGui::CalcTextSize(line.text.data(), line.text.data() + selStart).x;

			// While composing, the live text is drawn inline in the same highlight rectangle.
			const oc::string composedText = composing ? (m_composePrefix + m_pendingWord + "|") : oc::string();
			const float hiWidth = composing
				? oc::max(6.0f, ImGui::CalcTextSize(composedText.c_str()).x)
				// A blank placeholder line has a zero-width span; keep the box visible.
				: oc::max(6.0f, ImGui::CalcTextSize(line.text.data() + selStart, line.text.data() + selEnd).x);

			const ImVec2 rectMin(lineOrigin.x + indent + preWidth, lineOrigin.y);
			const ImVec2 rectMax(lineOrigin.x + indent + preWidth + hiWidth, lineOrigin.y + ImGui::GetTextLineHeight());
			drawList->AddRectFilled(rectMin, rectMax, ImGui::GetColorU32(ImVec4(1.0f, 0.80f, 0.24f, 0.27f)));
			drawList->AddRect(rectMin, rectMax, ImGui::GetColorU32(ImVec4(1.0f, 0.80f, 0.24f, 0.78f)));
			m_cursorScreenX = rectMin.x;
			m_cursorScreenY = rectMin.y;

			if (composing)
			{
				bool firstPiece = true;
				drawHighlightedRange(line, 0, selStart, firstPiece);
				ImGui::SameLine(0.0f, 0.0f);
				ImGui::TextUnformatted(composedText.c_str());
				bool postFirst = false; // mid-line: an empty post range must not leave a dangling SameLine
				drawHighlightedRange(line, selEnd, static_cast<int>(line.text.size()), postFirst);
				continue;
			}
		}

		bool firstPiece = true;
		drawHighlightedRange(line, 0, static_cast<int>(line.text.size()), firstPiece);
	}

	// Selects the nearest span on the clicked line; cancels any compose first.
	if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !m_formatted.empty())
	{
		m_statusMessage.clear();
		if (composing)
			cancelCompose();

		const ImVec2 mouse = ImGui::GetMousePos();
		int clickedLine = static_cast<int>((mouse.y - m_textOriginY) / m_lineHeight);
		clickedLine = oc::clamp(clickedLine, 0, static_cast<int>(m_formatted.size()) - 1);
		const SyntaxLine& line = m_formatted[clickedLine];
		const float indent = static_cast<float>(line.scopeLevel) * indentUnitWidth;
		const float relX = mouse.x - m_textOriginX - indent;

		int bestSpan = 0;
		float bestDist = oc::numeric_limits<float>::max();
		for (int s = 0; s < static_cast<int>(line.spans.size()); ++s)
		{
			const SyntaxSpan& span = line.spans[s];
			const float startX = ImGui::CalcTextSize(line.text.data(), line.text.data() + span.startCol).x;
			const float endX   = ImGui::CalcTextSize(line.text.data(), line.text.data() + span.endCol).x;
			const float midX = (startX + endX) * 0.5f;
			const float dist = std::abs(relX - midX);
			if (dist < bestDist)
			{
				bestDist = dist;
				bestSpan = s;
			}
		}
		if (io.KeyShift)
		{
			if (!hasLineSelection())
				m_selectAnchor = m_cursorLine;
			m_cursorLine = clickedLine;
			m_cursorSpan = 0;
		}
		else
		{
			// A press inside the selection grabs it; a press that never moves is a click.
			const bool inSelection = clickedLine >= selectedFirst && clickedLine <= selectedLast;
			m_lineDrag = inSelection ? LineDrag::Move : LineDrag::Select;
			m_lineDragStartLine = clickedLine;
			m_lineDragStartSpan = bestSpan;
			m_lineDragMoved = false;
			if (!inSelection)
			{
				m_selectAnchor = -1;
				m_cursorLine = clickedLine;
				m_cursorSpan = bestSpan;
			}
		}
	}

	if (m_lineDrag != LineDrag::None)
	{
		if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
		{
			if (m_lineDrag == LineDrag::Move && !m_lineDragMoved)
			{
				m_selectAnchor = -1;
				m_cursorLine = m_lineDragStartLine;
				m_cursorSpan = m_lineDragStartSpan;
			}
			m_lineDrag = LineDrag::None;
		}
		else if (!m_formatted.empty())
		{
			const int count = static_cast<int>(m_formatted.size());
			const int mouseLine = oc::clamp(static_cast<int>((ImGui::GetMousePos().y - m_textOriginY) / m_lineHeight), 0, count - 1);
			if (m_lineDrag == LineDrag::Select)
			{
				if (mouseLine != m_lineDragStartLine || hasLineSelection())
				{
					m_selectAnchor = m_lineDragStartLine;
					m_cursorLine = mouseLine;
					m_cursorSpan = 0;
				}
			}
			else
			{
				// One step per line crossed; a refusal stops the drag. The whole drag is one undo step.
				for (int step = 0; step < count; ++step)
				{
					int first = 0, last = 0;
					selectedLineRange(first, last);
					if (mouseLine >= first && mouseLine <= last)
						break;
					if (!moveSelectedLines(mouseLine < first ? -1 : +1))
						break;
					m_lineDragMoved = true;
				}
			}
		}
	}

	const float caretContentY = m_cursorLine * m_lineHeight;
	const float scrollY = ImGui::GetScrollY();
	const float childHeight = ImGui::GetWindowHeight();
	if (caretContentY < scrollY)
		ImGui::SetScrollY(caretContentY);
	else if (caretContentY + m_lineHeight > scrollY + childHeight)
		ImGui::SetScrollY(caretContentY + m_lineHeight - childHeight);

	ImGui::EndChild();
	ImGui::PopFont();

	if (m_statusMessage.empty() || m_statusIsError)
		ImGui::TextDisabled("%s", composeHint().c_str());
	else
		ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "%s", m_statusMessage.c_str());

	renderAutocompletePopup();
	renderErrorBox();
}

// Error box: floats above the cursor and takes no input or focus, so typing goes on through it.
namespace
{
	// The error lines of cl's output. Path and line number count the generated C++, so they are dropped.
	oc::string summarizeCompileErrors(const oc::string& output)
	{
		static constexpr int c_maxLines = 5;
		oc::string summary;
		int found = 0;
		size_t pos = 0;
		while (pos < output.size())
		{
			const size_t newline = output.find('\n', pos);
			oc::string line = output.substr(pos, newline == oc::string::npos ? oc::string::npos : newline - pos);
			pos = newline == oc::string::npos ? output.size() : newline + 1;
			const size_t marker = line.find(": error ");
			const size_t linkerMarker = line.find(": fatal error ");
			const size_t at = marker != oc::string::npos ? marker + 8 : linkerMarker != oc::string::npos ? linkerMarker + 14 : oc::string::npos;
			if (at == oc::string::npos)
				continue;
			if (++found <= c_maxLines)
			{
				while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
					line.pop_back();
				summary += "\n" + line.substr(at);
			}
		}
		if (found > c_maxLines)
			summary += "\n(" + oc::to_string(found - c_maxLines) + " more in the log)";
		return found > 0 ? summary : "\n" + output.substr(0, 300);
	}
}

void ScriptEditor::pollCompileReports()
{
	for (const ScriptCompileReport& report : Globals::scriptHost.takeCompileReports())
	{
		if (report.path != m_document.filePath)
			continue;
		if (!report.success)
			showError("Saved, but it does not compile:" + summarizeCompileErrors(report.errors), /*seconds*/ 30.0);
		else if (report.rebuildNeeded)
			setNotice("Saved, and it compiles. Scripts are built into this App: rebuild it to run the change.");
		else
			setNotice("Saved, compiled and reloaded.");
	}
}

void ScriptEditor::renderErrorBox()
{
	if (m_statusMessage.empty() || !m_statusIsError)
		return;
	static constexpr float c_maxWidth = 520.0f;
	const double now = ImGui::GetTime();
	if (m_errorShownAt < 0.0)
		m_errorShownAt = now;
	else if (now - m_errorShownAt > m_errorSeconds)
	{
		m_statusMessage.clear();
		return;
	}

	const ImVec2 windowPos = ImGui::GetWindowPos();
	const ImVec2 windowSize = ImGui::GetWindowSize();
	const float x = oc::clamp(m_cursorScreenX, windowPos.x, oc::max(windowPos.x, windowPos.x + windowSize.x - c_maxWidth));
	const bool above = m_cursorScreenY - windowPos.y > m_lineHeight * 3.0f;
	ImGui::SetNextWindowPos(ImVec2(x, above ? m_cursorScreenY - 2.0f : m_cursorScreenY + m_lineHeight + 2.0f), ImGuiCond_Always, ImVec2(0.0f, above ? 1.0f : 0.0f));
	ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.42f, 0.09f, 0.09f, 0.97f));
	ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.95f, 0.35f, 0.30f, 1.0f));
	ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.93f, 0.90f, 1.0f));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
	const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
		| ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize;
	ImGui::Begin("##se_error", nullptr, flags);
	ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + c_maxWidth);
	ImGui::TextUnformatted(m_statusMessage.c_str());
	ImGui::PopTextWrapPos();
	ImGui::End();
	ImGui::PopStyleVar();
	ImGui::PopStyleColor(3);
}

// The candidate list, below the cursor's highlight. The live compose text is drawn in the highlight, not here.
void ScriptEditor::renderAutocompletePopup()
{
	// An empty list with nothing typed: a resolved term waiting for an operator or a confirm.
	if (!hasCandidateList() || (m_candidates.empty() && m_pendingWord.empty()))
		return;

	// A long list shows a window of rows that follows the selection.
	static constexpr int c_maxRows = 12;
	const int count = static_cast<int>(m_candidates.size());
	const int rows = oc::min(count, c_maxRows);
	const int firstRow = count <= c_maxRows ? 0 : oc::clamp(m_candidateSelected - c_maxRows / 2, 0, count - c_maxRows);
	const float rowsHeight = (oc::max(rows, 1) + (count > rows ? 1 : 0)) * ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().WindowPadding.y * 2.0f;
	const bool below = m_cursorScreenY + m_lineHeight + rowsHeight <= ImGui::GetIO().DisplaySize.y;
	ImGui::SetNextWindowPos(ImVec2(m_cursorScreenX, below ? m_cursorScreenY + m_lineHeight : m_cursorScreenY), ImGuiCond_Always, ImVec2(0.0f, below ? 0.0f : 1.0f));
	ImGui::SetNextWindowBgAlpha(0.97f);
	const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
		| ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav
		| ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize;
	ImGui::Begin("##se_autocomplete", nullptr, flags);

	if (m_candidates.empty())
		ImGui::TextDisabled("(no matches)");
	for (int i = firstRow; i < firstRow + rows; ++i)
	{
		const Candidate& candidate = m_candidates[i];
		if (i == m_candidateSelected)
		{
			const ImVec2 rowMin = ImGui::GetCursorScreenPos();
			const ImVec2 textSize = ImGui::CalcTextSize(candidate.label.c_str());
			ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(rowMin.x - 2.0f, rowMin.y), ImVec2(rowMin.x + oc::max(textSize.x, ImGui::GetContentRegionAvail().x) + 2.0f, rowMin.y + textSize.y),
				ImGui::GetColorU32(ImGuiCol_Header));
		}
		ImGui::TextUnformatted(candidate.label.c_str());
		// Dimmed type of what the candidate yields.
		const DSLType type = candidateValueType(candidate);
		if (type != DSLType::Void)
		{
			ImGui::SameLine();
			ImGui::TextDisabled("%s", dslTypeName(type));
		}
	}
	if (count > rows)
		ImGui::TextDisabled("%d of %d", m_candidateSelected + 1, count);
	ImGui::End();
}

bool ScriptEditor::isComponentMemberReferenced(DSLType memberType) const
{
	// Matches the MemberAccess's own type, so no walk back to the owning declaration is needed.
	for (const oc::unique_ptr<DSLCodeLine>& line : m_document.file.lines)
		for (const oc::unique_ptr<DSLSymbol>& s : line->symbols)
			if (s->type == ST::MemberAccess && oc::get<DSLSymbol::MemberAccess>(s->data).type == memberType)
				return true;
	return false;
}

bool ScriptEditor::isDataFieldReferenced(const oc::string& name) const
{
	// Matched by receiver type: only self.data's members resolve to ScriptData, so a same-named self.pos is no hit.
	for (const oc::unique_ptr<DSLCodeLine>& line : m_document.file.lines)
		for (const oc::unique_ptr<DSLSymbol>& s : line->symbols)
			if (s->type == ST::MemberAccess)
			{
				const DSLSymbol::MemberAccess& m = oc::get<DSLSymbol::MemberAccess>(s->data);
				if (m.memberName == name && dslValueType(m.receiver) == DSLType::ScriptData)
					return true;
			}
	return false;
}

bool ScriptEditor::isEventReferenced(const oc::string& name) const
{
	// As isDataFieldReferenced, with receiver type ScriptEvents.
	for (const oc::unique_ptr<DSLCodeLine>& line : m_document.file.lines)
		for (const oc::unique_ptr<DSLSymbol>& s : line->symbols)
			if (s->type == ST::MemberAccess)
			{
				const DSLSymbol::MemberAccess& m = oc::get<DSLSymbol::MemberAccess>(s->data);
				if (m.memberName == name && dslValueType(m.receiver) == DSLType::ScriptEvents)
					return true;
			}
	return false;
}

DSLSymbol* ScriptEditor::findEntryFunctionHead(const char* name) const
{
	for (const oc::unique_ptr<DSLCodeLine>& line : m_document.file.lines)
	{
		DSLSymbol* head = line->head();
		if (line->scopeLevel == 0 && head != nullptr && head->type == ST::FunctionDeclaration
			&& oc::get<DSLSymbol::FunctionDeclaration>(head->data).name == name)
			return head;
	}
	return nullptr;
}

bool ScriptEditor::isEntryPointName(const oc::string& name) const
{
	return m_bindings.entryPointFor(name) != nullptr;
}

bool ScriptEditor::isLockedEntryFunction(const DSLSymbol* funcDecl) const
{
	if (funcDecl == nullptr || funcDecl->type != ST::FunctionDeclaration)
		return false;
	return isEntryPointName(oc::get<DSLSymbol::FunctionDeclaration>(funcDecl->data).name);
}

void ScriptEditor::toggleEntryFunction(const EntryPointDef& def, bool enable)
{
	DSLSymbol* existing = findEntryFunctionHead(def.name);
	if (enable)
	{
		if (existing != nullptr)
			return; // already present; the checkbox shows it checked

		auto headerPtr = oc::make_unique<DSLCodeLine>();
		headerPtr->scopeLevel = 0;
		DSLCodeLine& header = *headerPtr;
		m_document.file.lines.push_back(oc::move(headerPtr));

		oc::vector<DSLSymbol*> params;
		for (const EntryPointParam& param : def.dslParams)
		{
			DSLSymbol* typeSymbol = pushSymbol(header, ST::TypeDeclaration, DSLSymbol::TypeDeclaration{ param.type });
			params.push_back(pushSymbol(header, ST::VariableDeclaration, DSLSymbol::VariableDeclaration{ param.name, typeSymbol }));
		}
		pushSymbol(header, ST::FunctionDeclaration, DSLSymbol::FunctionDeclaration{ def.name, oc::move(params), DSLType::Void });

		seedStatementPlaceholder(insertLineAfter(header, header.scopeLevel + 1));
		return;
	}

	// Disable only when nothing would be lost.
	if (existing == nullptr)
		return;
	if (!isFunctionBodyDeletable(existing) || AutoCompleteRules::isFunctionReferenced(existing, m_document.file))
	{
		showError(oc::string("Can't remove '") + def.name + "' -- it has a body, or is still called elsewhere");
		return;
	}
	deleteEmptyBlock(existing);
}

// The bindings browser: an Entity section (self and its members; each requirable component nests under self with a
// require checkbox) and an Engine section (the free functions). Read-only apart from the require checkboxes.
void ScriptEditor::renderSidebarPanel()
{
	ImGui::BeginChild("##dsl_sidebar", ImVec2(m_sidebarWidth, 0.0f), ImGuiChildFlags_None);

	// The open document: Save, Reload and the file name (the full path is in the tooltip). Opening is in the Content browser.
	{
		const bool hasDocument = !m_document.filePath.empty();
		ImGui::BeginDisabled(!hasDocument);
		if (ImGui::Button("Save"))
			saveDocument();
		ImGui::SameLine();
		if (ImGui::Button("Reload"))
			loadDocument(m_document.filePath);
		ImGui::EndDisabled();
		ImGui::SameLine();
		const bool hasUnsavedChanges = !m_undoCurrentText.empty() && m_undoCurrentText != m_savedText;
		ImGui::TextDisabled("%s%s", hasDocument
			? FileSystem::filename(m_document.filePath).c_str() : "<no script open>", hasUnsavedChanges ? " *" : "");
		if (hasDocument && ImGui::IsItemHovered())
			ImGui::SetTooltip("%s", m_document.filePath.c_str());
		ImGui::Separator();
	}

	bool firstSegment = true;
	auto seg = [&firstSegment](const ImVec4& color, const char* text)
	{
		if (!firstSegment)
			ImGui::SameLine(0.0f, 0.0f);
		ImGui::TextColored(color, "%s", text);
		firstSegment = false;
	};
	auto drawFunction = [&](const BindingFunc& func)
	{
		firstSegment = true;
		if (func.returnType != DSLType::Void)
		{
			seg(kColType, dslTypeName(func.returnType));
			seg(kColPunct, " ");
		}
		seg(kColFunction, func.name);
		seg(kColPunct, "(");
		for (size_t i = 0; i < func.params.size(); ++i)
		{
			if (i > 0)
				seg(kColPunct, ", ");
			seg(kColType, dslTypeName(func.params[i].type));
			seg(kColPunct, " ");
			seg(kColVariable, func.params[i].name);
		}
		// Variadic callees show a trailing "..." (BindingFunc::isVariadic); nothing else in the signature says so.
		if (func.isVariadic)
			seg(kColPunct, func.params.empty() ? "..." : ", ...");
		seg(kColPunct, ")");
	};
	// Recursive: plain members draw as "type name"; engine-object members (self.physics) draw as a tree node of their binding object.
	// Component members draw only at the root (isRoot): their checkbox edits this script's require set, and other entities
	// are reached with ifexist. Structs are not browsed here (objectFor resolves binding objects only).
	oc::function<void(const BindingObject&, bool)> drawObjectContents = [&](const BindingObject& object, bool isRoot)
	{
		for (const BindingMember& member : object.members)
		{
			if (dslIsEngineObjectType(member.type))
			{
				// A member of the object's own type (self.parent) draws as a leaf: expanding it would never end.
				const BindingObject* nested = (member.type == object.type) ? nullptr : m_bindings.objectFor(member.type);
				if (nested == nullptr)
				{
					firstSegment = true;
					seg(kColType, dslTypeName(member.type));
					seg(kColPunct, " ");
					seg(kColVariable, member.name);
					continue;
				}
				if (member.selfOnly && !isRoot)
					continue;
				if (member.requiredComponent != DSLType::Void)
				{
					bool checkboxValue = dslIsComponentRequired(m_document, member.requiredComponent);
					if (ImGui::Checkbox((oc::string("##req_") + member.name).c_str(), &checkboxValue))
					{
						if (checkboxValue)
							m_document.requiredComponents.push_back(member.requiredComponent);
						else if (!isComponentMemberReferenced(member.type))
							oc::erase(m_document.requiredComponents, member.requiredComponent);
						else
							showError(oc::string("Can't un-require '") + member.name + "' -- the script still references it");
					}
					ImGui::SameLine();
					if (!dslIsComponentRequired(m_document, member.requiredComponent))
					{
						ImGui::TextDisabled("%s %s", dslTypeName(member.type), member.name);
						continue;
					}
				}
				if (ImGui::TreeNode(member.name, "%s %s", dslTypeName(member.type), member.name))
				{
					drawObjectContents(*nested, /*isRoot*/ false);
					ImGui::TreePop();
				}
				continue;
			}
			firstSegment = true;
			seg(kColType, dslTypeName(member.type));
			seg(kColPunct, " ");
			seg(kColVariable, member.name);
		}
		for (const BindingFunc& func : object.functions)
			drawFunction(func);
	};

	// EXPORTS: one checkbox per entry point (toggleEntryFunction). Checked = a matching top-level function exists.
	ImGui::TextDisabled("EXPORTS");
	for (const EntryPointDef& def : m_bindings.entryPoints())
	{
		bool checked = findEntryFunctionHead(def.name) != nullptr;
		if (ImGui::Checkbox(def.name, &checked))
			toggleEntryFunction(def, checked);
	}

	ImGui::Spacing();
	ImGui::Separator();
	// SCRIPT DATA: the document's own per-instance fields (self.data.<name>). Visibility: Hidden keeps a field internal;
	// Private / Public expose it to the editor. Arrays cannot be exposed, so their combo is disabled.
	ImGui::TextDisabled("SCRIPT DATA");
	for (size_t i = 0; i < m_document.dataFields.size(); ++i)
	{
		DSLDataField& field = m_document.dataFields[i];
		ImGui::PushID(static_cast<int>(i));
		const bool exposable = dslCanExposeFieldType(field.type);
		ImGui::BeginDisabled(!exposable);
		ImGui::SetNextItemWidth(70.0f);
		if (ImGui::BeginCombo("##fieldVis", dslFieldVisibilityName(field.visibility)))
		{
			for (const DSLFieldVisibility v : { DSLFieldVisibility::Hidden, DSLFieldVisibility::Private, DSLFieldVisibility::Public })
				if (ImGui::Selectable(dslFieldVisibilityName(v), v == field.visibility))
					field.visibility = v;
			ImGui::EndCombo();
		}
		ImGui::EndDisabled();
		ImGui::SameLine();
		firstSegment = true;
		seg(kColType, dslTypeName(field.type));
		seg(kColPunct, " ");
		seg(kColVariable, field.name.c_str());
		ImGui::SameLine();
		if (ImGui::SmallButton("x"))
		{
			if (!isDataFieldReferenced(field.name))
				m_document.dataFields.erase(m_document.dataFields.begin() + static_cast<std::ptrdiff_t>(i));
			else
				showError("Can't remove '" + field.name + "' -- the script still references it");
		}
		ImGui::PopID();
	}
	{
		// The typeKeywordCandidates set plus an array of each. Entity is not offered (see DSLDataField).
		oc::vector<DSLType> typeOptions = { DSLType::Int, DSLType::Float, DSLType::Bool, DSLType::String };
		for (size_t i = 0; i < m_bindings.structs().size(); ++i)
			typeOptions.push_back(dslStructType(static_cast<int>(i)));
		const size_t scalarCount = typeOptions.size();
		for (size_t i = 0; i < scalarCount; ++i)
			typeOptions.push_back(dslArrayOf(typeOptions[i]));

		ImGui::SetNextItemWidth(80.0f);
		if (ImGui::BeginCombo("##dataFieldType", dslTypeName(m_pendingDataFieldType)))
		{
			for (DSLType t : typeOptions)
				if (ImGui::Selectable(dslTypeName(t), t == m_pendingDataFieldType))
					m_pendingDataFieldType = t;
			ImGui::EndCombo();
		}
		ImGui::SameLine();
		ImGui::SetNextItemWidth(90.0f);
		ImGui::InputText("##dataFieldName", m_pendingDataFieldName, sizeof(m_pendingDataFieldName));
		ImGui::SameLine();
		if (ImGui::SmallButton("Add"))
		{
			const oc::string name = m_pendingDataFieldName;
			if (!isValidIdentifierName(name))
				showError("'" + name + "' isn't a valid field name");
			else if (AutoCompleteRules::isReservedWord(name))
				showError("'" + name + "' is reserved");
			else if (dslFindDataField(m_document.dataFields, name) != nullptr)
				showError("'" + name + "' is already a script data field");
			else
			{
				m_document.dataFields.push_back(DSLDataField{ name, m_pendingDataFieldType });
				m_pendingDataFieldName[0] = '\0';
			}
		}
	}

	ImGui::Spacing();
	ImGui::Separator();
	// EVENTS: this document's own named On Event entries (self.events.<name>, a read-only Int -- the entry's
	// index, compare against OnEvent's eventIdx), serialized as .dsl "//@@event <name>" lines. Just a name, no
	// type -- unlike SCRIPT DATA fields, there's nothing else to pick.
	ImGui::TextDisabled("EVENTS");
	for (size_t i = 0; i < m_document.eventNames.size(); ++i)
	{
		const oc::string& name = m_document.eventNames[i];
		ImGui::PushID(static_cast<int>(i));
		firstSegment = true;
		seg(kColType, "int");
		seg(kColPunct, " ");
		seg(kColVariable, name.c_str());
		ImGui::SameLine();
		if (ImGui::SmallButton("x"))
		{
			if (!isEventReferenced(name))
				m_document.eventNames.erase(m_document.eventNames.begin() + static_cast<std::ptrdiff_t>(i));
			else
				showError("Can't remove '" + name + "' -- the script still references it");
		}
		ImGui::PopID();
	}
	ImGui::SetNextItemWidth(170.0f);
	ImGui::InputText("##eventName", m_pendingEventName, sizeof(m_pendingEventName));
	ImGui::SameLine();
	if (ImGui::SmallButton("Add##addEvent"))
	{
		const oc::string name = m_pendingEventName;
		if (!isValidIdentifierName(name))
			showError("'" + name + "' isn't a valid event name");
		else if (AutoCompleteRules::isReservedWord(name))
			showError("'" + name + "' is reserved");
		else if (dslFindEventIndex(m_document.eventNames, name) >= 0)
			showError("'" + name + "' is already an event");
		else
		{
			m_document.eventNames.push_back(name);
			m_pendingEventName[0] = '\0';
		}
	}

	ImGui::Spacing();
	ImGui::Separator();
	ImGui::TextDisabled("VARIABLES");
	for (const BindingObject& object : m_bindings.objects())
	{
		if (object.name == nullptr || !object.sidebarTopLevel)
			continue;
		if (ImGui::TreeNode(object.name, "%s %s", dslTypeName(object.type), object.name))
		{
			drawObjectContents(object, /*isRoot*/ true);
			ImGui::TreePop();
		}
	}

	ImGui::Spacing();
	ImGui::Separator();
	ImGui::TextDisabled("GLOBAL");
	for (const BindingObject& object : m_bindings.objects())
		if (object.name == nullptr)
			drawObjectContents(object, /*isRoot*/ true);

	ImGui::Spacing();
	ImGui::Separator();
	ImGui::TextDisabled("TYPES");
	for (const BindingStruct& structDef : m_bindings.structs())
	{
		if (!ImGui::TreeNode(structDef.name))
			continue;
		firstSegment = true;
		seg(kColType, structDef.name);
		seg(kColPunct, "(");
		for (size_t i = 0; i < structDef.constructorParams.size(); ++i)
		{
			if (i > 0)
				seg(kColPunct, ", ");
			seg(kColType, dslTypeName(structDef.constructorParams[i].type));
			seg(kColPunct, " ");
			seg(kColVariable, structDef.constructorParams[i].name);
		}
		seg(kColPunct, ")");
		for (const BindingMember& member : structDef.members)
		{
			firstSegment = true;
			seg(kColType, dslTypeName(member.type));
			seg(kColPunct, " ");
			seg(kColVariable, member.name);
		}
		for (const BindingFunc& func : structDef.functions)
			drawFunction(func);
		ImGui::TreePop();
	}

	ImGui::EndChild();
}

void ScriptEditor::render()
{
	if (!m_built)
	{
		m_bindings.build(m_document.sidebar, m_builtins);
		m_built = true;
	}

	// Never zero lines: the cursor needs a line to compose on.
	if (m_document.file.lines.empty())
	{
		auto blankLine = oc::make_unique<DSLCodeLine>();
		DSLCodeLine& line = *blankLine;
		m_document.file.lines.push_back(oc::move(blankLine));
		seedStatementPlaceholder(line);
	}

	// The first line is always a blank top-level line, so a function can be added above the first one.
	// Re-seeded here, not at each mutation site.
	if (!isBlankStatementDSLLine(*m_document.file.lines.front()) || m_document.file.lines.front()->scopeLevel != 0)
	{
		auto blankLine = oc::make_unique<DSLCodeLine>();
		DSLCodeLine& line = *blankLine;
		line.scopeLevel = 0;
		m_document.file.lines.insert(m_document.file.lines.begin(), oc::move(blankLine));
		seedStatementPlaceholder(line);
		// Every line shifted down: the cursor and pending selection follow.
		if (m_cursorLine >= 0)
			++m_cursorLine;
		if (m_pendingSelectLineEnd >= 0)
			++m_pendingSelectLineEnd;
	}

	trackUndo();
	pollCompileReports();

	m_formatted = Syntax::format(m_document.file, m_compact);
	clampCursor();

	if (m_pendingSelectLineEnd >= 0 && !m_formatted.empty())
	{
		m_cursorLine = oc::clamp(m_pendingSelectLineEnd, 0, static_cast<int>(m_formatted.size()) - 1);
		m_cursorSpan = oc::max(0, static_cast<int>(m_formatted[m_cursorLine].spans.size()) - 1);
		m_pendingSelectLineEnd = -1;
	}

	if (m_pendingSelectTarget != nullptr)
	{
		bool found = false;
		for (int li = 0; li < static_cast<int>(m_formatted.size()) && !found; ++li)
			for (int si = 0; si < static_cast<int>(m_formatted[li].spans.size()) && !found; ++si)
				if (m_formatted[li].spans[si].symbol == m_pendingSelectTarget
					&& (m_pendingSelectOperatorIndex < 0 || m_formatted[li].spans[si].operatorIndex == m_pendingSelectOperatorIndex)
					&& m_formatted[li].spans[si].groupClose == m_pendingSelectGroupClose)
				{
					m_cursorLine = li;
					m_cursorSpan = si;
					found = true;
				}
		m_pendingSelectTarget = nullptr;
		m_pendingSelectOperatorIndex = -1;
		m_pendingSelectGroupClose = false;
	}

	if (m_pendingComposeReturnValue)
	{
		// Opens the return compose on the freshly seeded return slot. Escape leaves the blank statement line.
		m_pendingComposeReturnValue = false;
		enterChainStage(ComposeMode::ReturnValue);
	}

	m_hasFocus = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
	if (!m_hasFocus && m_composeMode != ComposeMode::None)
		cancelCompose(); // focus lost mid-compose: no unresolved edit is left

	// A .dsl dropped anywhere on this window opens here. A dropped .scr is left to the node editor.
	if (ImGui::BeginDragDropTargetCustom(
		ImRect(ImGui::GetWindowPos(), ImVec2(ImGui::GetWindowPos().x + ImGui::GetWindowSize().x,
			ImGui::GetWindowPos().y + ImGui::GetWindowSize().y)),
		ImGui::GetID("##dsl_drop")))
	{
		if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("SCRIPT_FILE"))
		{
			const oc::string droppedPath = static_cast<const char*>(payload->Data);
			if (FileSystem::extension(droppedPath) == ".dsl")
				requestOpen(droppedPath);
		}
		ImGui::EndDragDropTarget();
	}

	renderSidebarPanel();
	ImGui::SameLine();

	ImGui::PushStyleColor(ImGuiCol_Button,        ImVec4(0.28f, 0.28f, 0.28f, 0.60f));
	ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.50f, 0.50f, 0.50f, 0.80f));
	ImGui::PushStyleColor(ImGuiCol_ButtonActive,  ImVec4(0.50f, 0.50f, 0.50f, 1.00f));
	ImGui::Button("##dsl_sidebar_splitter", ImVec2(4.0f, -1.0f));
	if (ImGui::IsItemActive())
	{
		m_sidebarWidth += ImGui::GetIO().MouseDelta.x;
		m_sidebarWidth  = oc::clamp(m_sidebarWidth, 80.0f, 600.0f);
	}
	if (ImGui::IsItemHovered())
		ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
	ImGui::PopStyleColor(3);

	ImGui::SameLine();
	ImGui::BeginChild("##dsl_main", ImVec2(0.0f, 0.0f), false);

	renderTextArea();

	ImGui::EndChild();
}

void ScriptEditor::saveDocument()
{
	const oc::string& path = m_document.filePath;
	if (path.empty())
	{
		showError("No script open -- double-click a .dsl in the Content browser to open one");
		return;
	}
	if (ScriptLoader::save(m_document, path, Transpiler::transpile(m_document, m_bindings)))
	{
		Log::info("Script saved to " + path);
		setNotice("Saved " + path + ", compiling...");
		m_savedText = documentText();
		// Queued for ScriptHost to recompile and hot-reload. Drained by UI::takeScriptReloadRequests.
		m_pendingReloadRequests.push_back(path);
	}
	else
	{
		Log::error("Failed to write " + path);
		showError("Not saved: cannot write " + path);
	}
}

void ScriptEditor::loadDocument(const oc::string& path)
{
	if (path.empty())
		return;
	cancelCompose(); // resolve any in-flight edit before the old document is replaced
	const ScriptLoader::LoadResult result = ScriptLoader::load(m_document, path, m_builtins, m_bindings);
	if (!result.success)
	{
		Log::error("Failed to load script: " + result.error);
		showError("Not opened: " + result.error); // its line number means something here: it is the file's own
		return;
	}
	m_document.filePath = path;
	// Symbol pointers of the old document are dead: reset all selection state.
	resetAfterDocumentReplaced();
	m_undoStack.clear();
	m_redoStack.clear();
	m_undoCurrentText.clear();
	m_undoDirty = true;
	Log::info("Script loaded from " + path);
}

// Works on the expanded rendering whatever the view mode; the loader is guaranteed to parse only that form.
void ScriptEditor::copySelection()
{
	if (m_document.file.lines.empty())
		return;
	const oc::vector<SyntaxLine> expanded = Syntax::format(m_document.file, /*compact*/ false);
	if (expanded.empty())
		return;
	const int idx = oc::clamp(m_cursorLine, 0, static_cast<int>(expanded.size()) - 1);
	int first = idx, last = idx;

	if (hasLineSelection())
		selectedLineRange(first, last);

	oc::string text;
	const int base = expanded[first].scopeLevel;
	for (int i = first; i <= last; ++i)
	{
		for (int tab = expanded[i].scopeLevel - base; tab > 0; --tab)
			text += '\t';
		text += expanded[i].text;
		text += '\n';
	}
	ImGui::SetClipboardText(text.c_str());
}

// Builds the whole document as text, the clipboard spliced in at the cursor, and reparses it. loadFromText leaves the
// document untouched on failure, so a bad paste is never half-applied.
void ScriptEditor::pasteClipboard()
{
	const char* clip = ImGui::GetClipboardText();
	if (clip == nullptr || *clip == '\0')
		return;
	cancelCompose(); // a compose never touches the document, so nothing is lost

	const oc::vector<SyntaxLine> expanded = Syntax::format(m_document.file, /*compact*/ false);
	int insertAfter = expanded.empty() ? -1 : oc::clamp(m_cursorLine, 0, static_cast<int>(expanded.size()) - 1);
	int indent = 0;
	if (insertAfter >= 0)
	{
		const SyntaxLine& cur = expanded[insertAfter];
		indent = cur.scopeLevel;
		if (cur.sourceLine != nullptr && Syntax::isBlockOpener(cur.sourceLine->head()))
			++indent; // below a block header: inside its body, as Enter does
	}

	// Leading tabs carry the fragment's nesting, rebased to the insertion indent. Trailing blank lines drop; interior ones stay.
	oc::vector<oc::pair<int, oc::string>> clipLines;
	{
		const oc::string_view all(clip);
		int minTabs = INT_MAX;
		size_t pos = 0;
		while (pos <= all.size())
		{
			const size_t newline = all.find('\n', pos);
			oc::string_view line = all.substr(pos, newline == oc::string_view::npos ? all.size() - pos : newline - pos);
			pos = (newline == oc::string_view::npos) ? all.size() + 1 : newline + 1;
			if (!line.empty() && line.back() == '\r')
				line.remove_suffix(1);
			int tabs = 0;
			while (tabs < static_cast<int>(line.size()) && line[tabs] == '\t')
				++tabs;
			const oc::string body(line.substr(static_cast<size_t>(tabs)));
			clipLines.emplace_back(tabs, body);
			if (!body.empty())
				minTabs = oc::min(minTabs, tabs);
		}
		while (!clipLines.empty() && clipLines.back().second.empty())
			clipLines.pop_back();
		if (clipLines.empty() || minTabs == INT_MAX)
			return; // nothing but whitespace
		for (auto& [tabs, body] : clipLines)
			tabs = indent + oc::max(0, tabs - minTabs);

		// A header copied without its `end` is closed here as an empty block: the document cannot hold an open block.
		oc::vector<int> openBlocks;
		for (const auto& [tabs, body] : clipLines)
		{
			if (body == "end")
			{
				if (!openBlocks.empty())
					openBlocks.pop_back();
			}
			else
			{
				for (const char* opener : { "function ", "if ", "while ", "for ", "foreach ", "ifexist " })
					if (body.rfind(opener, 0) == 0)
						openBlocks.push_back(tabs);
			}
		}
		for (; !openBlocks.empty(); openBlocks.pop_back())
			clipLines.emplace_back(openBlocks.back(), oc::string("end"));
	}

	oc::string text = "//@@dsl 1\n" + ScriptLoader::directiveText(m_document);
	const auto emit = [&text](int tabs, const oc::string& body)
	{
		text += "//@";
		for (int t = 0; t < tabs; ++t)
			text += '\t';
		text += body;
		text += '\n';
	};
	for (int i = 0; i < static_cast<int>(expanded.size()); ++i)
	{
		emit(expanded[i].scopeLevel, expanded[i].text);
		if (i == insertAfter)
			for (const auto& [tabs, body] : clipLines)
				emit(tabs, body);
	}
	if (insertAfter < 0)
		for (const auto& [tabs, body] : clipLines)
			emit(tabs, body);
	text += "//@@end\n";

	const ScriptLoader::LoadResult result = ScriptLoader::loadFromText(m_document, text, "paste", m_builtins, m_bindings);
	if (!result.success)
	{
		showError("Not pasted: " + loaderReason(result.error));
		return;
	}

	// Symbol pointers are dead after the replace; land on the last pasted line.
	resetAfterDocumentReplaced();
	m_pendingSelectLineEnd = insertAfter + static_cast<int>(clipLines.size());
}

bool ScriptEditor::loadText(const oc::string& text, oc::string& outError)
{
	if (!m_built)
	{
		m_bindings.build(m_document.sidebar, m_builtins);
		m_built = true;
	}
	cancelCompose();
	const ScriptLoader::LoadResult result = ScriptLoader::loadFromText(m_document, text, "text", m_builtins, m_bindings);
	if (!result.success)
	{
		outError = result.error;
		return false;
	}
	m_document.filePath.clear();
	resetAfterDocumentReplaced();
	m_undoStack.clear();
	m_redoStack.clear();
	m_undoCurrentText.clear();
	m_undoDirty = true;
	return true;
}

oc::string ScriptEditor::documentText()
{
	oc::string text = "//@@dsl 1\n" + ScriptLoader::directiveText(m_document);
	for (const SyntaxLine& line : Syntax::format(m_document.file, /*compact*/ false))
	{
		text += "//@";
		for (int t = 0; t < line.scopeLevel; ++t)
			text += '\t';
		text += line.text;
		text += '\n';
	}
	return text + "//@@end\n";
}

bool ScriptEditor::documentLoads(oc::string& outError)
{
	const oc::string text = documentText();
	DSL copy;
	copy.sidebar = oc::move(m_document.sidebar); // the loader resolves names against the built bindings
	const ScriptLoader::LoadResult result = ScriptLoader::loadFromText(copy, text, "text", m_builtins, m_bindings);
	m_document.sidebar = oc::move(copy.sidebar);
	if (!result.success)
		outError = result.error;
	return result.success;
}

namespace
{
	const char* composeModeName(int mode)
	{
		static constexpr const char* names[] = {
			"None", "FilterCandidates", "DeclareName", "DeclareValue", "Rename", "ConditionLeft", "ConditionOp", "ConditionRight",
			"FunctionDeclareName", "FunctionParamType", "FunctionParamName", "FunctionReturnType",
			"ForVarType", "ForVarName", "ForVarValue", "ForConditionOp", "ForConditionValue", "ForIncrementOp", "ForIncrementValue",
			"ReassignValue", "EditExpr", "ReplaceOperator", "ReturnValue", "CallArgValue", "ForConditionLeft", "ReassignOp", "CommentText",
			"MemberSelect", "FunctionDeclareDone", "FunctionDeclareReturnType", "ForEachType", "ForEachName", "ForEachSource",
			"IfExistType", "IfExistName", "IfExistSource", "IfExistKey",
		};
		return mode >= 0 && mode < static_cast<int>(std::size(names)) ? names[mode] : "?";
	}
}

// The cursor line as renderTextArea draws it, without colors.
oc::string ScriptEditor::describeCursorLine() const
{
	if (m_cursorLine < 0 || m_cursorLine >= static_cast<int>(m_formatted.size()))
		return "(no line)";
	const SyntaxLine& line = m_formatted[m_cursorLine];
	oc::string indent(static_cast<size_t>(line.scopeLevel) * 2, ' ');
	const bool composing = m_composeMode != ComposeMode::None;
	if (line.spans.empty())
		return indent + (composing ? "<<" + m_composePrefix + m_pendingWord + "|>>" : line.text);
	const SyntaxSpan& span = line.spans[oc::clamp(m_cursorSpan, 0, static_cast<int>(line.spans.size()) - 1)];
	const bool wholeLine = composing && (m_redeclareTarget != nullptr || m_reassignEditExpr != nullptr || m_flowEditLine != nullptr);
	const bool cover = composing && !wholeLine && m_composeCoverStart >= 0;
	const int selStart = wholeLine ? 0 : cover ? m_composeCoverStart : span.startCol;
	const int selEnd = wholeLine ? static_cast<int>(line.text.size()) : cover ? m_composeCoverEnd : span.endCol;
	const oc::string inner = composing ? "<<" + m_composePrefix + m_pendingWord + "|>>" : "[" + line.text.substr(selStart, selEnd - selStart) + "]";
	return indent + line.text.substr(0, selStart) + inner + line.text.substr(selEnd);
}

oc::string ScriptEditor::describeState(int contextLines) const
{
	oc::string out = "mode " + oc::string(composeModeName(static_cast<int>(m_composeMode))) + ", line " + oc::to_string(m_cursorLine)
		+ " of " + oc::to_string(m_formatted.size()) + "\n";
	if (!m_statusMessage.empty())
		out += oc::string(m_statusIsError ? "error box: " : "status: ") + m_statusMessage + "\n";
	const int count = static_cast<int>(m_formatted.size());
	const int first = contextLines < 0 ? 0 : oc::max(0, m_cursorLine - contextLines);
	const int last = contextLines < 0 ? count - 1 : oc::min(count - 1, m_cursorLine + contextLines);
	int selectedFirst = 0, selectedLast = -1;
	if (hasLineSelection() && count > 0)
		selectedLineRange(selectedFirst, selectedLast);
	for (int i = first; i <= last; ++i)
	{
		out += (i == m_cursorLine ? "> " : (i >= selectedFirst && i <= selectedLast) ? "| " : "  ");
		out += i == m_cursorLine ? describeCursorLine() : oc::string(static_cast<size_t>(m_formatted[i].scopeLevel) * 2, ' ') + m_formatted[i].text;
		out += '\n';
		if (i == m_cursorLine && hasCandidateList())
		{
			if (m_candidates.empty() && !m_pendingWord.empty())
				out += "    (no matches)\n";
			for (int c = 0; c < static_cast<int>(m_candidates.size()); ++c)
				out += oc::string(c == m_candidateSelected ? "    * " : "      ") + m_candidates[c].label + "\n";
		}
	}
	return out;
}

oc::string ScriptEditor::describeStateShort() const
{
	oc::string out = oc::string(composeModeName(static_cast<int>(m_composeMode))) + " | " + describeCursorLine();
	if (hasLineSelection() && !m_formatted.empty())
	{
		int first = 0, last = 0;
		selectedLineRange(first, last);
		out += "  sel " + oc::to_string(first) + "-" + oc::to_string(last);
	}
	if (!m_statusMessage.empty())
		out += "  !" + m_statusMessage;
	if (hasCandidateList())
	{
		out += "  {" + oc::to_string(m_candidates.size()) + ":";
		const int count = oc::min(static_cast<int>(m_candidates.size()), 5);
		for (int c = 0; c < count; ++c)
		{
			const int index = (m_candidateSelected + c) % static_cast<int>(m_candidates.size());
			out += (c == 0 ? " *" : " ") + m_candidates[index].label;
		}
		out += count < static_cast<int>(m_candidates.size()) ? " ...}" : "}";
	}
	return out;
}

void ScriptEditor::linePosition(int line, float& outX, float& outY) const
{
	outX = m_textOriginX + 40.0f;
	outY = m_textOriginY + (static_cast<float>(line) + 0.5f) * m_lineHeight;
}

void ScriptEditor::requestOpen(const oc::string& path)
{
	if (path.empty() || path == m_document.filePath)
		return;
	loadDocument(path);
}
