// The one table that says which built-in module belongs to which feature flag (include/ylang/features.hpp, docs/build-flags.md).
// The strict checker, the compiler of the VM and the transpilers call it at an import, so a module that was left out is a normal error naming the flag.
#include "ylang/features.hpp"

namespace ylang {
namespace {
struct Row { const char *name; const char *flag; const char *what; bool on; };
const Row rows[] = {
	{"Events", "YLANG_WITH_EVENTS", "keyboard and mouse events", YLANG_WITH_EVENTS != 0},
	{"Serial", "YLANG_WITH_SERIAL", "serial ports", YLANG_WITH_SERIAL != 0},
	{"Regex", "YLANG_WITH_REGEX", "regular expressions", YLANG_WITH_REGEX != 0},
	{"Json", "YLANG_WITH_JSON", "JSON", YLANG_WITH_JSON != 0},
	{"FileStream", "YLANG_WITH_FILESTREAM", "file streams", YLANG_WITH_FILESTREAM != 0},
	{"Process", "YLANG_WITH_PROCESS", "starting other programs", YLANG_WITH_PROCESS != 0},
	{"Hash", "YLANG_WITH_HASH", "hashes", YLANG_WITH_HASH != 0},
	{"Encoding", "YLANG_WITH_HASH", "text encodings (base64, hex, ...)", YLANG_WITH_HASH != 0},
	{"Ffi", "YLANG_WITH_FFI", "calls into C libraries", YLANG_WITH_FFI != 0},
	{"extern", "YLANG_WITH_FFI", "`extern` blocks (calls into C libraries)", YLANG_WITH_FFI != 0},
	{"old-backend", "YLANG_WITH_OLD_BACKEND", "the native backend for programs that are not `#mode=strict`", YLANG_WITH_OLD_BACKEND != 0},
};
std::string text(const Row &r, const char *what) {
	return std::string(what) + " is not part of this build of ymm: " + r.what + " was left out (cmake -D" + r.flag + "=ON puts it back; see docs/build-flags.md)";
}
} // namespace

std::string leftOutModule(const std::string &lib) {
	for (const Row &r : rows)
		if (!r.on && lib == r.name) return text(r, ("the module '" + lib + "'").c_str());
	return "";
}

std::string leftOutFeature(const std::string &feature) {
	for (const Row &r : rows)
		if (!r.on && feature == r.name) return text(r, feature == "extern" ? "`extern`" : "this");
	return "";
}
} // namespace ylang

// What a feature that was left out still owes to the rest of the library: the symbols the other files name. Nothing can reach them (the module is not there to make the values).
#if !YLANG_WITH_FILESTREAM
#include "methods_ext.hpp"
std::string removedFileName(const std::string &) { return ""; }
const XTable &extFileTable() { static const XTable none; return none; }
long long fileSizeOf(FileObject *, int, int) { return 0; }
Value fileLines(FileObject *, int, int) { return Value::List({}); }
#endif
#if !YLANG_WITH_FFI
#include "ylang/ffi.hpp"
namespace ffi {
bool resolveSymbol(const std::vector<std::string> &, const std::string &, void **, std::string &errType, std::string &errMsg) {
	errType = "ImportError";
	errMsg = ylang::leftOutFeature("Ffi");
	return false;
}
void *freeFunction(const std::vector<std::string> &, const std::string &) { return nullptr; }
void setErrno(int) {}
} // namespace ffi
#endif
