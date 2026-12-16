import Core;
import File;
import Script;
import Entity;

// DslCompiler: writes the .dsl file the Script Editor's Save produces. Usage: Docs/Context/DslCompiler/CONTEXT.md.
// Only registerScriptDslBindings runs. main() exits via _Exit: the engine's global teardown would touch uninitialized state.
// Input is an existing .dsl, or raw DSL text (tab-indented, directives with a single '@'), which is wrapped in markers.
static int compileDsl(const oc::string& inputPath, const oc::string& outputPath)
{
	registerScriptDslBindings();

	DSL document;
	oc::vector<oc::unique_ptr<DSLSymbol>> builtins;
	Globals::scriptBindings.build(document.sidebar, builtins);

	// A console tool: everything runs on its one (main) thread by design.
	const FileSystem::AllowMainThreadIO allowIo;
	if (!FileSystem::exists(inputPath))
	{
		std::cout << "error: cannot open '" << inputPath << "'\n";
		return 1;
	}
	std::istringstream in(oc::toStd(FileSystem::readFileStr(inputPath)));
	oc::vector<oc::string> lines;
	bool alreadyWrapped = false;
	for (oc::string raw; oc::getline(in, raw); )
	{
		if (!raw.empty() && raw.back() == '\r')
			raw.pop_back();
		alreadyWrapped = alreadyWrapped || raw.rfind("//@@dsl", 0) == 0;
		lines.push_back(oc::move(raw));
	}
	oc::string loadPath = inputPath;
	oc::string tempPath;
	int lineShift = 0;
	if (!alreadyWrapped)
	{
		oc::string wrapped = "//@@dsl 1\n";
		lineShift = 1; // the inserted header shifts every line number the loader reports by one
		for (const oc::string& line : lines)
			wrapped += "//@" + line + "\n";
		wrapped += "//@@end\n";
		tempPath = outputPath + ".wrap.tmp";
		if (!FileSystem::writeFileStr(tempPath, wrapped))
		{
			std::cout << "error: cannot write '" << tempPath << "'\n";
			return 1;
		}
		loadPath = tempPath;
	}

	const ScriptLoader::LoadResult result = ScriptLoader::load(document, loadPath, builtins, Globals::scriptBindings);
	if (!tempPath.empty())
		FileSystem::remove(tempPath);
	if (!result.success)
	{
		oc::string error = result.error; // "<path>(<line>): <what>"
		if (!tempPath.empty() && error.rfind(tempPath + "(", 0) == 0)
		{
			const size_t close = error.find(')');
			const int line = std::atoi(error.c_str() + tempPath.size() + 1);
			error = inputPath + "(" + oc::to_string(oc::max(1, line - lineShift)) + ")"
				+ (close != oc::string::npos ? error.substr(close + 1) : oc::string());
		}
		std::cout << "error: " << error << "\n";
		return 1;
	}

	if (!ScriptLoader::save(document, outputPath, Transpiler::transpile(document, Globals::scriptBindings)))
	{
		std::cout << "error: cannot write '" << outputPath << "'\n";
		return 1;
	}
	std::cout << "wrote " << outputPath << "\n";
	return 0;
}

// --compile: the same compile and load as F6. A non-empty dllPath means the script compiled and exports entry points.
static int compileOutput(const oc::string& outputPath)
{
	const ScriptModule* module = Globals::scriptHost.getOrLoad(outputPath, /*forceRecompile*/ true);
	if (module == nullptr || module->dllPath.empty())
	{
		std::cout << "error: compile failed for '" << outputPath << "' (cl output above)\n";
		return 1;
	}
	std::cout << "compiled OK: " << module->dllPath << "\n  entry points:";
	if (module->onSpawn != nullptr)        std::cout << " OnSpawn";
	if (module->update != nullptr)         std::cout << " Update";
	if (module->onDestroy != nullptr)      std::cout << " OnDestroy";
	if (module->onEvent != nullptr)        std::cout << " OnEvent";
	if (module->onPhysicsEvent != nullptr) std::cout << " OnPhysicsEvent";
	std::cout << "\n  script data: " << module->dataSize << " bytes, required components mask: 0x"
		<< std::hex << module->requiredComponents << std::dec;
	if (!module->eventNames.empty())
	{
		std::cout << ", events:";
		for (const oc::string& name : module->eventNames)
			std::cout << " " << name;
	}
	std::cout << "\n";
	return 0;
}

int main(int argc, char* argv[])
{
	Globals::profiler.endStaticInit();
	FileSystem::initialize(); // relative paths resolve against Assets/, like everywhere else in the engine

	bool checkCompile = false;
	oc::vector<oc::string> paths;
	for (int i = 1; i < argc; ++i)
	{
		const oc::string_view arg = argv[i];
		if (arg == "--compile" || arg == "-c")
			checkCompile = true;
		else
			paths.push_back(oc::string(arg));
	}
	if (paths.empty() || paths.size() > 2)
	{
		std::cout << "usage: DslCompiler <input> [output.dsl] [--compile]\n"
			"  input:     raw DSL text (see Docs/Context/DslCompiler/CONTEXT.md) or an existing .dsl\n"
			"  output:    defaults to the input path with a .dsl extension\n"
			"  --compile: after writing, cl-compile + load the output via ScriptHost (the F6 pipeline)\n"
			"  relative paths resolve against Assets/\n";
		std::cout.flush();
		std::_Exit(1);
	}
	const oc::string& input = paths[0];
	const oc::string output = paths.size() > 1 ? paths[1]
		: FileSystem::replaceExtension(input, ".dsl");

	int code = compileDsl(input, output);
	if (code == 0 && checkCompile)
		code = compileOutput(output);
	// Skip the global dtors: nothing was initialized.
	std::cout.flush();
	std::_Exit(code);
}
