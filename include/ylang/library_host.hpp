// A library on Windows. There a DLL is linked only when every function it calls is known, and an inline variable of a header is one per DLL; a library needs the functions and
// the variables of the program that loads it (ymm, or one made with `ymm -t`). That program exports ylang_host(), which hands out this table. Elsewhere the loader does all this.
// A library says `#define YLANG_LIBRARY` before the first of these headers (ymmlib.hpp does). YLANG_HOST_TABLE alone uses the table on any system: so it is tested on Linux.
#ifndef YLANG_LIBRARY_HOST_HPP
#define YLANG_LIBRARY_HOST_HPP
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#ifdef _MSC_VER
#include "msvc_compat.hpp" // like the other public headers
#endif

struct Chunk;
struct DeclaredRefObject;
struct Env;
struct InstanceObject;
struct Interpreter;
struct MethodCallExpr;
struct ModuleInfo;
struct ShapeCtr;
struct TaskCtx;
struct TaskHot;
struct Value;
struct VM;

// New members only at the end, and never change or reorder one: a library reads the table of the ymm that loaded it, which may be older or newer than the headers the library was built with.
struct YlangHost {
	size_t size; // sizeof(YlangHost) of the ymm: a library that needs more is refused before it reads past the end
	// variables
	TaskHot *(*g_hot)(); // functions: the variable is per thread where the system allows it
	TaskCtx **(*g_taskCtx)();
	std::atomic<uint64_t> *g_classEpoch;
	bool *g_vmMt, *g_vmGcOff, *anyModuleLoaded;
	ShapeCtr *g_envShape;
	std::shared_ptr<Env> *builtinEnv;
	std::shared_ptr<ModuleInfo> *currentLoadingModule;
	std::vector<std::shared_ptr<ModuleInfo>> *loadedModules;
	long *g_maxCallDepth;
	// objects.hpp
	Value *(*deadRefTarget)();
	void (*throwDeadReference)();
	void (*registerDestructible)(InstanceObject *);
	void (*destroyInstance)(InstanceObject *);
	TaskCtx *(*taskCtxInit)();
	void (*normalizeVectorElements)(std::vector<Value> &);
	void (*valueToString)(const Value &, int, int, std::string &);
	void (*checkStore)(DeclaredRefObject &, const Value &, int, int);
	bool (*isTruthy)(const Value &);
	bool (*strictEquals)(const Value &, const Value &);
	size_t (*hash)(const Value &);
	void (*bigInt)(const std::string &, Value &);
	void (*envSet)(Env &, const std::string &, Value &, bool, bool);
	void (*envGet)(Env &, const std::string &, Value &);
	void (*initInterpreter)(Interpreter &);
	void (*resolveImport)(Interpreter &, const std::string &, const std::vector<std::string> &, const std::shared_ptr<Env> &);
	void (*resolveMethods)(Interpreter &, MethodCallExpr *, Value &);
	// vm.hpp
	void (*run)(VM &, Chunk &);
	// conc.hpp
	int (*concWaitFdFor)(int, bool, double, int, int);
	bool (*concCanYield)();
	void (*concOffload)(const std::function<void()> &, int, int);
	void (*concSpawn)(std::function<void()> &);
	void (*concBridgeLock)();
	void (*concBridgeUnlock)();
};

#if defined(YLANG_LIBRARY) && defined(_WIN32) && !defined(YLANG_HOST_TABLE)
#define YLANG_HOST_TABLE
#endif

#ifdef YLANG_HOST_TABLE
#ifdef _WIN32
struct HINSTANCE__; // as in windows.h, whose macros and names a library may not want
extern "C" __declspec(dllimport) HINSTANCE__ *__stdcall GetModuleHandleW(const wchar_t *);
extern "C" __declspec(dllimport) intptr_t(__stdcall *__stdcall GetProcAddress(HINSTANCE__ *, const char *))();
#else
#include <dlfcn.h>
#endif
#include <cstdio>
#include <cstdlib>
inline const YlangHost &ylangHost() {
	static const YlangHost *const table = []() -> const YlangHost * {
#ifdef _WIN32
		auto get = (const YlangHost *(*)())GetProcAddress(GetModuleHandleW(nullptr), "ylang_host");
#else
		auto get = (const YlangHost *(*)())dlsym(RTLD_DEFAULT, "ylang_host");
#endif
		const YlangHost *t = get ? get() : nullptr;
		if (!t || t->size < sizeof(YlangHost)) { // this runs while the library is loaded, before ymm looks at the ABI stamp; _Exit: the loader lock is held
			std::fputs(t ? "error: a y-- library was built for a newer ymm than this one: run `yenv update`\n" : "error: a y-- library was loaded by a program that is not ymm (or by an old ymm: run `yenv update`)\n", stderr);
			std::fflush(stderr);
			std::_Exit(1);
		}
		return t;
	}();
	return *table;
}
#ifdef _WIN32
#define YLANG_HOST_HIDDEN
#else
#define YLANG_HOST_HIDDEN __attribute__((visibility("hidden"))) // else the dynamic linker binds the name to ymm's variable of the same name, and the reference is read as the variable
#endif
#define YLANG_SHARED(type, name, init) inline type &name YLANG_HOST_HIDDEN = *ylangHost().name
#define YLANG_SHARED_PER_THREAD(type, name, init) inline type &name YLANG_HOST_HIDDEN = *ylangHost().name()
#else
#define YLANG_SHARED(type, name, init) inline type name init
#define YLANG_SHARED_PER_THREAD(type, name, init) inline type name init
#endif
#endif // YLANG_LIBRARY_HOST_HPP
