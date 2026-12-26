#include "internal.hpp"
#include <filesystem>

// the name `import Math` / `import "dir/f.ymm"` binds: the file name without directory and `.ymm` (as the VM's compiler derives it)
std::string importModuleName(const std::string &path) {
	size_t slash = path.find_last_of("/\\");
	std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
	if (name.length() > 4 && name.compare(name.length() - 4, 4, ".ymm") == 0)
		name = name.substr(0, name.length() - 4);
	return name;
}

// an import of a file or an installed library: the VM's own OP_IMPORT (and the binding code the compiler
// emits after it) is compiled here and run at run time on transpiled_vm, so the module loader, const rules,
// idempotence and the circular-import error are the VM's
// local: the import is inside a function or block, its names become locals (see __y_run_import_scoped)
std::string CppTranspiler::emitVMImport(ImportStmt *imp, bool local) {
	if (!fileImport && imp->libName.size() > 4 && imp->libName.compare(imp->libName.size() - 4, 4, ".ymm") == 0) fileImport = imp;
	Chunk ic;
	ByteCodeCompiler bc(&ic);
	bc.compileStmt(imp);
	bc.emitByte(OpCode::OP_NOTYPE, imp->line, 0);
	bc.emitByte(OpCode::OP_RETURN, imp->line, 0);
	std::string codeLit, constLit;
	for (uint8_t b : ic.code)
		codeLit += std::to_string((int)b) + ",";
	for (const Value &v : ic.constants)
		constLit += serializeValue(v) + ",";
	std::string line = std::to_string(imp->line), col = std::to_string(imp->col);
	std::string srcDir; // D172: the folder of the importing file, baked in: the program finds its modules there wherever it is started from
	if (!lexSourcePath.empty()) {
		std::error_code ec;
		srcDir = std::filesystem::weakly_canonical(std::filesystem::absolute(std::filesystem::path(lexSourcePath), ec), ec).parent_path().string();
	}
	std::string init = (srcDir.empty() ? std::string() : "transpiled_vm.moduleDir = " + cppStr(srcDir) + "; ") + "static Chunk ic; if (ic.code.empty()) { ic.code = {" + codeLit + "}; ic.constants = {" + constLit + "}; ic.lines.assign(ic.code.size(), " + line +
		"); ic.columns.assign(ic.code.size(), " + col + "); } ";
	if (!local)
		return "    { " + init + "__y_run_import(ic); }\n";
	std::string names = imp->symbols.empty() ? importModuleName(imp->libName) : "";
	std::string bind;
	for (const auto &n : imp->symbols.empty() ? std::vector<std::string>{names} : imp->symbols) {
		bind += " __y_bind_import(_sc, current_env, " + cppStr(n) + ");";
		shadowWithEnv(n);
	}
	return "    { " + init + "auto _sc = __y_run_import_scoped(ic);" + bind + " }\n";
}
