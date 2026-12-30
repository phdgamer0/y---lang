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

struct BigIntObject;
struct Chunk;
struct ClassObject;
struct DeclaredRefObject;
struct Env;
struct HeapObject;
struct InstanceObject;
struct Interpreter;
struct LangError;
struct MethodCallExpr;
struct ModuleInfo;
struct ParamSpec;
struct RangeObject;
struct ShapeCtr;
struct TaskCtx;
struct TaskHot;
struct Value;
struct VM;

enum class CopyMode;
enum YlangBigOp { YBIG_ADD, YBIG_SUB, YBIG_ABS_ADD, YBIG_ABS_SUB, YBIG_AND, YBIG_OR, YBIG_XOR, YBIG_SHL, YBIG_SHR, YBIG_LSHIFT, YBIG_LESS, YBIG_DIVMOD }; // YlangHost::bigIntOp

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
	bool *g_userHooks;
	bool *(*g_cloneDunders)(); // per thread, like g_hot
	bool *(*g_transferCopy)();
	bool *(*g_shareInstances)();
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
	Value (*deepCopy)(const Value &);
	bool (*isSharedMutable)(const Value &);
	bool (*typeStays)(const ParamSpec &, const Value &);
	Value (*weakResolveSlow)(const Value &);
	bool (*lessValue)(const Value &, const Value &, const std::shared_ptr<Env> &, const std::function<Value(MethodCallExpr *)> &,
		const std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> &);
	bool (*bigIntOp)(int op, const BigIntObject &a, const BigIntObject &b, long long n, BigIntObject *out, BigIntObject *out2); // op: YlangBigOp; the result goes to out (DIVMOD: out the quotient, out2 the rest); LESS returns it
	void (*bigIntMul)(const std::vector<uint32_t> &, const std::vector<uint32_t> &, std::vector<uint32_t> &);
	Value (*bigIntPow)(Value, Value);
	Value (*shallowCopy)(const Value &);
	Value (*applyCopy)(const Value &, CopyMode);
	Value (*defaultOf)(int); // a ValueType
	void (*printValue)(const Value &);
	void (*newFixed)(uint8_t, long long, Value &); // Value::Fixed
	void (*newFixedFloat)(uint8_t, double, Value &);
	void (*newRange)(double, double, double, bool, bool, bool, bool, bool, Value &);
	void (*newInstance)(const Value &, Value &);
	void (*callFunction)(Interpreter &, const Value &, const Value *, size_t, int, int, Value &);
	void (*callNested)(const std::shared_ptr<Env> &, const std::function<Value(MethodCallExpr *)> &, const std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> &, const Value &, const Value *, size_t, int, int, Value &);
	ClassObject *(*builtinClass)(const std::string &);
	bool (*classIsA)(ClassObject *, const std::string &);
	void (*errorInstance)(const LangError &, Value &);
	// vm.hpp
	void (*run)(VM &, Chunk &);
	void (*markObject)(VM &, HeapObject *);
	// conc.hpp
	int (*concWaitFdFor)(int, bool, double, int, int);
	bool (*concCanYield)();
	void (*concOffload)(const std::function<void()> &, int, int);
	void (*concSpawn)(std::function<void()> &);
	void (*concBridgeLock)();
	void (*concBridgeUnlock)();
	void (*concWaitFd)(int, bool, int, int);
	int (*concTaskStack)(const char *);
	bool (*concStdinBuffered)();
	int (*concThreadId)();
	void (*concThreadName)(std::string &);
	void (*printWarning)(const LangError &);
	void (*bigIntToString)(BigIntObject *, std::string &);
	void (*makeError)(const std::string &, const std::string &, int, int, LangError &);
	void (*envAssign)(Env &, const std::string &, Value &);
	void (*envDeclare)(Env &, const std::string &, Value &, bool, bool);
	long long (*rangeLength)(const RangeObject *);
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
#define YLANG_EXTERN_SHARED(type, name) inline type &name YLANG_HOST_HIDDEN = *ylangHost().name // ymm defines it in a .cpp: only a library takes it from the table
#define YLANG_EXTERN_SHARED_PER_THREAD(type, name) inline type &name YLANG_HOST_HIDDEN = *ylangHost().name()
#define YLANG_SHARED_PER_THREAD(type, name, init) inline type &name YLANG_HOST_HIDDEN = *ylangHost().name() // (Visual Studio: YLANG_VM_TLS is empty, so there is one per process, and a thread that a library starts sees the values of the main thread)
#else
#define YLANG_SHARED(type, name, init) inline type name init
#define YLANG_SHARED_PER_THREAD(type, name, init) inline type name init
#define YLANG_EXTERN_SHARED(type, name) extern type name
#define YLANG_EXTERN_SHARED_PER_THREAD(type, name) extern type name
#endif
#endif // YLANG_LIBRARY_HOST_HPP
