export module Script:ScriptLoader;

import Core;
import :DSL;
import :ScriptBindings;

// Save and load of the .dsl file. The DSL block is the expanded view, prefixed "//@" between "//@@dsl 1" and "//@@end".
// load() refuses a file that does not resolve, with a line-numbered error. See Docs/Context/Script/CONTEXT.md (The .dsl file format).
export class ScriptLoader
{
public:
	struct LoadResult
	{
		bool success = false;
		oc::string error; // human-readable, "<path>(<line>): <what>" -- empty on success
	};

	// Writes generatedCode, then the DSL block. False if the file cannot be written.
	// Refuses a container mutated while a foreach / ifexist reads it (a safety rule, run by save and load alike).
	// outLineIndex indexes document.file.lines.
	static bool checkContainerMutations(const DSL& document, oc::string& outError, int& outLineIndex);

	static bool save(DSL& document, const oc::string& path, const oc::string& generatedCode);

	// The //@@require, //@@data and //@@event lines, as save() writes them.
	static oc::string directiveText(const DSL& document);

	// Parses the DSL block from text. On failure the document is untouched (the paste path relies on this).
	static LoadResult loadFromText(DSL& document, const oc::string& text, const oc::string& originName,
		const oc::vector<oc::unique_ptr<DSLSymbol>>& builtins, const ScriptBindings& bindings);

	// Replaces the document's lines on success; on failure the document is untouched.
	// A reference to a component the script does not require is a load error.
	static LoadResult load(DSL& document, const oc::string& path, const oc::vector<oc::unique_ptr<DSLSymbol>>& builtins,
		const ScriptBindings& bindings);
};
