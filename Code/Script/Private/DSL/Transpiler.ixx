export module Script:Transpiler;

import Core;
import :DSL;
import :ScriptBindings;

// Emits the C++ of a DSL document: one free function per DSL function. ctx, self and scriptData are injected
// as leading parameters. Rules: Script CONTEXT.md, "What the transpiler emits".
export class Transpiler
{
public:
	static oc::string transpile(const DSL& document, const ScriptBindings& bindings);
};
