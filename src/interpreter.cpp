#include "ylang/features.hpp"
#include "ylang/vm.hpp"
#include "ylang/conc.hpp"
#include "ylang/stdlib_args.hpp"
#include <map>
#include <mutex>
#include <cstring>
#include "ylang/diagnostics.hpp"
#include "ylang/strict_sigs.hpp"
#include "ylang/objects.hpp"
#include "ylang/diagnostics.hpp"
#include "installed_ymm.hpp"

static bool bigIntHostOp(int op, const BigIntObject &a, const BigIntObject &b, long long n, BigIntObject *out, BigIntObject *out2) {
	auto put = [](BigIntObject *to, BigIntObject &&r) { to->chunks = std::move(r.chunks); to->isNegative = r.isNegative; };
	switch (op) {
	case YBIG_ADD: put(out, a + b); break;
	case YBIG_SUB: put(out, a - b); break;
	case YBIG_ABS_ADD: put(out, a.absAdd(b)); break;
	case YBIG_ABS_SUB: put(out, a.absSub(b)); break;
	case YBIG_AND: put(out, a & b); break;
	case YBIG_OR: put(out, a | b); break;
	case YBIG_XOR: put(out, a ^ b); break;
	case YBIG_SHL: put(out, a << n); break;
	case YBIG_SHR: put(out, a >> n); break;
	case YBIG_LSHIFT: { BigIntObject r = a; r.lshift((int)n); put(out, std::move(r)); break; }
	case YBIG_LESS: return a < b;
	case YBIG_DIVMOD: { auto qr = a.divMod(b); put(out, std::move(qr.first)); put(out2, std::move(qr.second)); break; }
	}
	return false;
}

// what a library on Windows takes from this program (library_host.hpp)
extern "C" YLANG_ABI_EXPORT const YlangHost *ylang_host() {
	static const YlangHost table = {
		sizeof(YlangHost), [] { return &g_hot; }, [] { return &g_taskCtx; }, &g_classEpoch, &g_vmMt, &g_vmGcOff, &anyModuleLoaded, &g_envShape, &builtinEnv, &currentLoadingModule, &loadedModules, &g_maxCallDepth,
		&g_userHooks, [] { return &g_cloneDunders; }, [] { return &g_transferCopy; }, [] { return &g_shareInstances; },
		deadRefTarget, throwDeadReference, registerDestructible, destroyInstance, taskCtxInit, normalizeVectorElements,
		[](const Value &v, int l, int c, std::string &out) { out = valueToString(v, l, c); },
		[](DeclaredRefObject &r, const Value &v, int l, int c) { r.DeclaredRefObject::checkStore(v, l, c); },
		[](const Value &v) { return v.isTruthy(); },
		[](const Value &a, const Value &b) { return a.strictEquals(b); },
		[](const Value &v) { return ValueHash()(v); },
		[](const std::string &digits, Value &out) { out = Value::BigInt(digits); },
		[](Env &e, const std::string &n, Value &v, bool locked, bool isConst) { e.set(n, std::move(v), locked, isConst); },
		[](Env &e, const std::string &n, Value &out) { out = e.get(n); },
		[](Interpreter &i) { i.init(); },
		[](Interpreter &i, const std::string &lib, const std::vector<std::string> &names, const std::shared_ptr<Env> &to) { i.resolveImport(lib, names, to); },
		[](Interpreter &i, MethodCallExpr *m, Value &out) { out = i.Resolve_methods(m); },
		deepCopy, isSharedMutable, typeStays, weakResolveSlow, lessValue, bigIntHostOp,
		[](const std::vector<uint32_t> &a, const std::vector<uint32_t> &b, std::vector<uint32_t> &out) { out = BigIntObject::karatsubaMul(a, b); },
		[](Value a, Value b) { return BigIntObject::pow(std::move(a), std::move(b)); },
		shallowCopy, applyCopy, [](int t) { return defaultOf((ValueType)t); }, [](const Value &v) { printValue(v); },
		[](uint8_t kind, long long bits, Value &out) { out = Value::Fixed(kind, bits); },
		[](uint8_t kind, double d, Value &out) { out = Value::FixedFloat(kind, d); },
		[](double s, double e, double st, bool si, bool ei, bool f, bool locked, bool isConst, Value &out) { out = Value::Range(s, e, st, si, ei, f, locked, isConst); },
		[](const Value &cls, Value &out) { out = Value::Instance(cls); },
		[](Interpreter &i, const Value &fn, const Value *args, size_t n, int l, int c, Value &out) { out = i.callFunction(fn, args, n, l, c); },
		[](const std::shared_ptr<Env> &g, const std::function<Value(MethodCallExpr *)> &mr, const std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> &ir, const Value &fn, const Value *args, size_t n, int l, int c, Value &out) { out = callNested(g, mr, ir, fn, args, n, l, c); },
		builtinClass, classIsA, [](const LangError &e, Value &out) { out = errorInstance(e); },
		[](VM &vm, Chunk &c) { vm.run(c); },
		[](VM &vm, HeapObject *o) { vm.markObject(o); },
		concWaitFdFor, concCanYield, concOffload,
		[](std::function<void()> &body) { concSpawn(std::move(body)); },
		concBridgeLock, concBridgeUnlock,
		concWaitFd, concTaskStack, concStdinBuffered, concThreadId, [](std::string &out) { out = concThreadName(); },
		printWarning, [](BigIntObject *b, std::string &out) { out = bigIntToString(b); },
		[](const std::string &type, const std::string &text, int l, int c, LangError &out) { out = makeError(type, text, l, c); },
		[](Env &e, const std::string &n, Value &v) { e.assign(n, std::move(v)); },
		[](Env &e, const std::string &n, Value &v, bool locked, bool isConst) { e.declare(n, std::move(v), locked, isConst); }, rangeLength,
	};
	return &table;
}

Interpreter::Interpreter() { init(); }

void Interpreter::init() {
		enableColors();
		env = std::make_shared<Env>();
		env->set("None", Value::None(), true);
		registerStdLib();
		registerBuiltinClasses(*env);
		if (!builtinEnv) {
			builtinEnv = std::make_shared<Env>();
			builtinEnv->vars = env->vars;
		}
		instanceTextHook = [this](const Value &v, std::string &out) {
			return runInstanceMethod(v, "__display__", out, 0, 0) || runInstanceMethod(v, "__to_string__", out, 0, 0);
		};
		instanceInspectHook = [this](const Value &v, std::string &out) { return runInstanceMethod(v, "__inspect__", out, 0, 0); };
	}

// the built-in methods (src/methods.cpp) get their arguments as nodes that hold finished values: the VM and the native runtime computed them
Value Interpreter::eval(Expr *e) {
	if (!e)
		return Value::None();
	if (auto *ve = dynamic_cast<ValueExpr *>(e))
		return ve->val;
	throw RuntimeError("internal error: a built-in method got an expression that is not a value", e->line, e->col);
}

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#ifdef __linux__
#include <elf.h>
#include <link.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#endif

std::filesystem::path selfPath() {
#if defined(_WIN32)
	std::wstring w(32768, L'\0');
	w.resize(GetModuleFileNameW(nullptr, w.data(), (DWORD)w.size()));
	return w;
#elif defined(__APPLE__)
	char buf[4096];
	uint32_t n = sizeof buf;
	std::error_code ec;
	return _NSGetExecutablePath(buf, &n) == 0 ? std::filesystem::weakly_canonical(buf, ec) : std::filesystem::path();
#else
	std::error_code ec;
	return std::filesystem::read_symlink("/proc/self/exe", ec);
#endif
}

// the places where `import Raylib` looks for liby-raylib.so, in order: library files are installed lowercase
static std::vector<std::string> libraryPaths(const std::string &lib) {
#ifdef _WIN32
	const std::string prefix = "y-", suffix = ".dll";
#elif defined(__APPLE__)
	const std::string prefix = "liby-", suffix = ".dylib";
#else
	const std::string prefix = "liby-", suffix = ".so";
#endif
	std::string lower = lib;
	std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) { return std::tolower(ch); });
	const std::string yenv = yenvDir(), beside = selfPath().parent_path().u8string(); // beside: a program that is handed on with its libraries in one folder
	std::vector<std::string> searchPaths;
	for (const std::string &name : {lib, lower}) {
		std::string file = prefix + name + suffix;
		searchPaths.push_back("./" + file);
		searchPaths.push_back("build/" + file);
		if (!beside.empty())
			searchPaths.push_back(beside + "/" + file);
		if (!yenv.empty())
			searchPaths.push_back(yenv + "/lib/" + file);
	}
	return searchPaths;
}
static std::map<std::string, void (*)(std::shared_ptr<Env>, const std::vector<std::string> &)> &staticModules() {
	static std::map<std::string, void (*)(std::shared_ptr<Env>, const std::vector<std::string> &)> m; // filled before main by the file cmake/static_app writes
	return m;
}
bool Interpreter::addStaticModule(const std::string &lowerName, void (*load)(std::shared_ptr<Env>, const std::vector<std::string> &)) {
	return staticModules().emplace(lowerName, load).second;
}

std::string libraryFile(const std::string &module) {
	if (!staticModules().empty()) return ""; // a self-contained program never looks at the libraries of the machine it runs on
	static std::mutex lock;
	static std::unordered_map<std::string, std::string> found; // asked for every built-in module by each interpreter
	std::lock_guard<std::mutex> g(lock);
	auto it = found.find(module);
	if (it != found.end()) return it->second;
	std::string file;
	std::error_code ec;
	for (const std::string &p : libraryPaths(module))
		if (std::filesystem::exists(p, ec)) { file = p; break; }
	return found[module] = file;
}

bool Interpreter::builtinModule(const std::string &name) const { return modules.count(name) && libraryFile(name).empty(); } // an installed library wins (owner, 2026-12-23)

#ifndef _WIN32
// The stamp of this library. On Linux an inline variable is a "unique" symbol: dlsym() answers with the copy of the library that was loaded first, so an outdated
// library passed the check whenever an up-to-date one came before it. The hash table of the library itself (DT_GNU_HASH, already in memory) gives its own copy.
static const YlangAbiStamp *ownStamp(void *handle) {
#ifdef __linux__
	struct link_map *lm = nullptr;
	if (dlinfo(handle, RTLD_DI_LINKMAP, &lm) == 0 && lm && lm->l_ld) {
		const ElfW(Sym) *syms = nullptr;
		const char *strs = nullptr;
		const uint32_t *hash = nullptr;
		for (const ElfW(Dyn) *d = lm->l_ld; d->d_tag != DT_NULL; d++) {
			const ElfW(Addr) at = d->d_un.d_ptr < lm->l_addr ? d->d_un.d_ptr + lm->l_addr : d->d_un.d_ptr; // (glibc has put the address of the loaded library in, musl has not)
			if (d->d_tag == DT_SYMTAB) syms = reinterpret_cast<const ElfW(Sym) *>(at);
			else if (d->d_tag == DT_STRTAB) strs = reinterpret_cast<const char *>(at);
			else if (d->d_tag == DT_GNU_HASH) hash = reinterpret_cast<const uint32_t *>(at);
		}
		if (syms && strs && hash) {
			const char *name = "ylang_abi_stamp";
			uint32_t h = 5381;
			for (const char *c = name; *c; c++) h = h * 33 + (unsigned char)*c;
			const uint32_t buckets = hash[0], first = hash[1]; // [2], [3]: the size and the shift of the filter between the header and the buckets
			const uint32_t *bucket = reinterpret_cast<const uint32_t *>(reinterpret_cast<const ElfW(Addr) *>(hash + 4) + hash[2]), *chain = bucket + buckets;
			uint32_t i = buckets ? bucket[h % buckets] : 0;
			if (i < first) return nullptr;
			for (;; i++) {
				const uint32_t x = chain[i - first];
				if ((x | 1) == (h | 1) && std::strcmp(strs + syms[i].st_name, name) == 0) return reinterpret_cast<const YlangAbiStamp *>(lm->l_addr + syms[i].st_value);
				if (x & 1) return nullptr;
			}
		}
	}
#endif
	return (const YlangAbiStamp *)dlsym(handle, "ylang_abi_stamp");
}
#endif

// Binds what an import asks for. The entry point of a library makes new classes each time it runs and its C++ code knows only the newest ones, so it runs once
// in the process: every module that imports the library then sees the same classes.
void Interpreter::bindLibrary(void (*load)(std::shared_ptr<Env>, const std::vector<std::string> &), const std::shared_ptr<Env> &target, const std::vector<std::string> &names) {
	static auto &loaded = *new std::map<void (*)(std::shared_ptr<Env>, const std::vector<std::string> &), std::shared_ptr<Env>>; // never freed: the libraries' own statics point into it
	auto it = loaded.find(load);
	if (it == loaded.end()) {
		auto home = std::make_shared<Env>();
		home->parent = env; // a library looks up built-in classes (Enum) here
		load(home, {});
		it = loaded.emplace(load, home).first;
	}
	std::vector<std::string> missing;
	for (auto &kv : it->second->vars) { // the namespace, always bound
		target->set(kv.first, kv.second.value, kv.second.isLocked, kv.second.isConst);
		if (kv.second.value.type != ValueType::CLASS) continue;
		auto &members = static_cast<ClassObject *>(kv.second.value.ref.get())->staticFields;
		if (names.size() == 1 && names[0] == "*")
			for (auto &m : members) target->set(m.first, m.second, true, true);
		else
			for (const std::string &n : names)
				if (auto m = members.find(n); m != members.end()) target->set(n, m->second, true, true);
				else missing.push_back(n);
	}
	if (!missing.empty()) load(target, missing); // a library that keeps a name out of its namespace
}

void importNames(const std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> &load, const std::string &lib, const std::vector<std::string> &symbols, const std::shared_ptr<Env> &globals) {
	// what each set of globals has from which library: "Math", "Math.Sqrt", "Math.*". A table, not a field of VM or Env (libraries know their layout);
	// the weak_ptr keeps the address from being used again, so a new module never finds the names of a dead one.
	thread_local std::map<std::weak_ptr<Env>, std::unordered_set<std::string>, std::owner_less<std::weak_ptr<Env>>> done;
	auto &names = done[globals];
	if (names.insert(lib).second)
		load(lib, symbols, globals);
	else { // the library again: only what is not there yet
		auto again = std::make_shared<Env>();
		load(lib, symbols, again);
		for (auto &kv : again->vars)
			if (!globals->exists(kv.first) || !(names.count(lib + "." + kv.first) || names.count(lib + ".*")))
				globals->set(kv.first, kv.second.value, kv.second.isLocked, kv.second.isConst);
	}
	for (auto &sym : symbols)
		names.insert(lib + "." + sym);
}

void Interpreter::resolveImport(std::string lib, std::vector<std::string> sym, std::shared_ptr<Env> targetEnv) {
	if (!staticModules().empty()) {
		std::string low = lib;
		for (char &c : low) c = (char)std::tolower((unsigned char)c);
		auto it = staticModules().find(low);
		if (it != staticModules().end()) {
			bindLibrary(it->second, targetEnv, sym);
			return;
		}
	}
	if (builtinModule(lib)) {
		// importing the same module again is a no-op (its name is a constant)
		if (sym.empty() && targetEnv->existsLocal(lib) && targetEnv->vars.at(lib).isConst)
			return;
		this->modules[lib](targetEnv, sym);
		return;
	}

	const std::vector<std::string> searchPaths = staticModules().empty() ? libraryPaths(lib) : std::vector<std::string>();

	std::cout.flush(); // a library that finds its host table wrong ends the process with _Exit while it loads (library_host.hpp): the output so far must be out
	void *handle = nullptr;
	std::string loadedPath, whyNot; // whyNot (Windows): the system's reason for the first library file that exists but did not load
	for (const auto &path : searchPaths) {
#ifdef _WIN32
		// the absolute path with LOAD_WITH_ALTERED_SEARCH_PATH: the DLLs that lie next to the library are found, whatever the current folder is
		std::error_code ec;
		const std::filesystem::path full = std::filesystem::absolute(std::filesystem::u8path(path), ec);
		handle = (void *)LoadLibraryExW(full.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
		if (!handle && whyNot.empty() && std::filesystem::exists(full, ec)) {
			const DWORD code = GetLastError();
			wchar_t *msg = nullptr;
			FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, (LPWSTR)&msg, 0, nullptr);
			std::string text = msg ? std::filesystem::path(msg).u8string() : "error " + std::to_string(code);
			if (msg) LocalFree(msg);
			while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
			whyNot = "the library '" + lib + "' (" + path + ") exists but cannot be loaded: " + text + " (error " + std::to_string(code) + ")";
		}
#else
		handle = dlopen(path.c_str(), RTLD_LAZY);
#endif
		if (handle) {
			loadedPath = path;
			break;
		}
	}
	if (!handle && !whyNot.empty())
		throw ImportError(whyNot, 0, 0).help("the usual cause is another DLL that it needs and that is not found next to it or in the PATH; the library must also be built for the same kind of ymm (64 bit, same compiler)");

	if (!handle) {
		std::vector<string> names;
		names.reserve(this->modules.size());
		for (const auto &kv : this->modules)
			names.push_back(kv.first);
		if (std::string out = ylang::leftOutModule(lib); !out.empty()) throw ModuleNotFoundError(out, 0, 0);
		auto err = ModuleNotFoundError("Unknown module '" + lib + "'", 0, 0);
		string nearest = closestMatch(lib, names);
		if (!nearest.empty())
			err.help("did you mean '" + nearest + "'?");
		else if (!lib.empty() && isupper((unsigned char)lib[0]))
			err.help("the library '" + lib + "' is not installed; install it with `yenv install " + lib + "`, or to import a file name it with its extension: import \"" + lib + ".ymm\"");
		else
			err.help("to import a file, name it with its extension: import \"" + lib + ".ymm\"");
		throw err;
	}

	// the library carries the ABI stamp of the headers it was built with (include/ylang/abi.hpp): a mismatch would crash
	{
#ifdef _WIN32
		const YlangAbiStamp *theirs = (const YlangAbiStamp *)GetProcAddress((HMODULE)handle, "ylang_abi_stamp");
#else
		const YlangAbiStamp *theirs = ownStamp(handle);
#endif
		const YlangAbiStamp &mine = ylang_abi_stamp;
		const std::string where = "the library '" + lib + "' (" + loadedPath + ")";
		if (!theirs)
			throw ImportError(where + " has no ABI stamp: it was built against older ymm headers", 0, 0)
				.help("rebuild it with the current headers (`yenv install " + lib + "`, or the library's own build)");
		if (theirs->version != mine.version || std::memcmp(theirs, &mine, sizeof(YlangAbiStamp)) != 0)
			throw ImportError(where + " was built for ABI " + std::to_string(theirs->version) + " (object sizes " + std::to_string(theirs->sizeofValue) + "/" +
				std::to_string(theirs->sizeofClassObject) + "/" + std::to_string(theirs->sizeofInstanceObject) + "/" + std::to_string(theirs->sizeofFunctionObject) +
				") but this ymm is ABI " + std::to_string(mine.version) + " (" + std::to_string(mine.sizeofValue) + "/" + std::to_string(mine.sizeofClassObject) + "/" +
				std::to_string(mine.sizeofInstanceObject) + "/" + std::to_string(mine.sizeofFunctionObject) + ")", 0, 0)
				.help(theirs->version == mine.version ? "the same ABI number but other object sizes: the library was built by another compiler (it must be the one that built ymm) or with other headers; rebuild it (`yenv install " + lib + "`, or the library's own build)"
													  : "rebuild it with the current headers (`yenv install " + lib + "`, or the library's own build)");
	}

	typedef void (*LoadModuleFunc)(std::shared_ptr<Env>, const std::vector<std::string> &);
#ifdef _WIN32
	LoadModuleFunc loadFunc = (LoadModuleFunc)GetProcAddress((HMODULE)handle, "YlangLoadModule");
#else
	LoadModuleFunc loadFunc = (LoadModuleFunc)dlsym(handle, "YlangLoadModule");
#endif

	if (!loadFunc) {
		throw ImportError("Invalid module library (missing YlangLoadModule entry point): " + lib, 0, 0);
	}

	bindLibrary(loadFunc, targetEnv, sym);
}

Value Interpreter::callFunction(const Value &fn, const Value *args, size_t n, int line, int col) {
	return callNested(env, [this](MethodCallExpr *m) { return Resolve_methods(m); },
		[this](std::string lib, std::vector<std::string> sym, std::shared_ptr<Env> targetEnv) { resolveImport(lib, sym, targetEnv); }, fn, args, n, line, col);
}

bool Interpreter::runInstanceMethod(const Value &v, const std::string &method, std::string &out, int l, int c) {
	if (v.type != ValueType::INSTANCE)
		return false;
	auto *instance = static_cast<InstanceObject *>(v.ref.get());
	ClassObject *methodOwner = nullptr;
	for (auto *ancestor : instance->klass->mro) {
		if (ancestor->methods.count(method)) {
			methodOwner = ancestor;
			break;
		}
	}
	if (!methodOwner)
		return false;
	Value objVal;
	objVal.type = ValueType::CLASS;
	objVal.ref = std::shared_ptr<HeapObject>(instance->klass, [](HeapObject *) {});
	const Value args[] = {v, objVal};
	Value res = callFunction(methodOwner->methods[method].func, args, 2, l, c); // an error in the method reaches the caller
	if (res.type != ValueType::STRING && (method == "__display__" || method == "__to_string__" || method == "__inspect__"))
		throw TypeError(method + "() must return a string, got " + valueToString(Value::String(typeName(res.type))), l, c);
	out = res.type == ValueType::STRING ? res.asString() : valueToString(res);
	return true;
}

Value Interpreter::nativePrint(const vector<Value> &args, int l, int c, bool newline, bool toStderr) {
	std::string sep = " ";
	size_t shown = args.size(); // the values; named arguments follow them
	if (shown && isKwPack(args[shown - 1])) {
		const auto &given = static_cast<PairedObject *>(args[shown - 1].ref.get())->pairs;
		const std::string fn = std::string(toStderr ? "e" : "") + (newline ? "println" : "print");
		if (given.empty() || given[0].first.asString() != "sep" || (shown > 1 && isKwPack(args[shown - 2])))
			namedArgFail(fn, args, "*values, %sep = \" \"", l, c);
		if (given[0].second.type != ValueType::STRING)
			throw TypeError("'sep' of '" + fn + "' takes str, not " + typeName(given[0].second.type), l, c);
		sep = given[0].second.asString();
		shown--;
	}
	auto runMagic = [&](const Value &v, const std::string &method, std::string &out) -> bool {
		return runInstanceMethod(v, method, out, l, c);
	};
	Inspector containerInspector = [&](const Value &v) -> std::string {
		std::string res;
		if (!runMagic(v, "__inspect__", res))
			runMagic(v, "__display__", res);
		return res;
	};
	// a container or object may hold a dead reference (ReferenceError while it is shown): build the text first so nothing half-printed is left behind
	bool buffer = toStderr; // eprint / eprintln always build the text first: one write, never torn by another task
	for (const Value &a : args)
		buffer = buffer || a.type == ValueType::LIST || a.type == ValueType::DICT || a.type == ValueType::SET || a.type == ValueType::TUPLE || a.type == ValueType::VECTOR || a.type == ValueType::REFERENCE;
	std::ostringstream captured;
	std::streambuf *realBuf = nullptr;
	if (buffer)
		realBuf = std::cout.rdbuf(captured.rdbuf());
	struct Restore {
		std::streambuf *b;
		~Restore() {
			if (b)
				std::cout.rdbuf(b);
		}
	} restore{realBuf};
	for (size_t i = 0; i < shown; i++) {
		std::unordered_set<const HeapObject *> seen;
		std::string output;
		if (runMagic(args[i], "__display__", output) || runMagic(args[i], "__to_string__", output))
			std::cout << output;
		else // __inspect__ is only for objects shown inside a container: a bare instance prints as <Class instance>
			printValue(args[i], seen, false, args[i].type == ValueType::INSTANCE ? nullptr : &containerInspector);
		if (i + 1 < shown)
			std::cout << sep;
	}
	if (newline)
		std::cout << "\n";
	if (buffer) {
		std::cout.rdbuf(realBuf);
		restore.b = nullptr;
		if (toStderr) {
			const std::string text = captured.str();
			std::cerr.write(text.data(), (std::streamsize)text.size()); // cerr is tied to cout: what stdout holds is out first
			std::cerr.flush();
		} else
			std::cout << captured.str();
	}
	return Value::None();
}
