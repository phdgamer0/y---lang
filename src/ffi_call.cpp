// FFI in the VM (docs/ffi.md): `__ffi_bind` loads the library and finds the symbol when an `extern` block runs, `__ffi_call` marshals the
// arguments by the declared types and makes the call through libffi. The Ffi module holds the raw-memory helpers.
// Without libffi (no YLANG_HAVE_FFI) the declarations still parse and check; running an extern block raises FFIError.
#include "ylang/vm.hpp"
#include "objects.hpp"
#include "types.hpp"
#include "ylang/bytes_kit.hpp"
#include "ylang/conc.hpp" // concThreadId: the Thread.start thread an extern handle is pinned to
#include "ylang/ffi.hpp"
#include "ylang/fixed.hpp"
#include "installed_ymm.hpp"
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#ifdef YLANG_HAVE_FFI
#include <ffi.h>
#endif

namespace {
// ------------------------------------------------------------------ libraries
struct LibH {
	void *h = nullptr;
	bool dflt = false; // the process itself (c and m when the C runtime has no file of its own to open)
	std::string name;  // the file that was opened
};
std::map<std::string, LibH> g_libs; // by the declared name, never unloaded: function pointers stay valid

bool endsWith(const std::string &s, const char *suf) {
	size_t n = std::strlen(suf);
	return s.size() >= n && s.compare(s.size() - n, n, suf) == 0;
}
std::vector<std::string> candidates(const std::string &n) {
	std::vector<std::string> c;
	std::string yenv = yenvDir();
	if (!yenv.empty()) yenv += "/lib/";
#ifdef _WIN32
	const char *os = "win";
#elif defined(__APPLE__)
	const char *os = "mac";
#else
	const char *os = "linux";
#endif
	if (n == "c" || n == "m") {
		if (!std::strcmp(os, "linux")) c.push_back(n == "c" ? "libc.so.6" : "libm.so.6");
		else if (!std::strcmp(os, "mac")) c.push_back("libSystem.B.dylib");
		else c.push_back("ucrtbase.dll");
		return c;
	}
	bool isPath = n.find('/') != std::string::npos || n.find('\\') != std::string::npos || endsWith(n, ".so") || endsWith(n, ".dylib") || endsWith(n, ".dll") || n.find(".so.") != std::string::npos;
	if (isPath) {
		c.push_back(n);
		if (!yenv.empty() && n.find('/') == std::string::npos && n.find('\\') == std::string::npos)
			c.push_back(yenv + n);
		return c;
	}
	std::string file = !std::strcmp(os, "win") ? n + ".dll" : !std::strcmp(os, "mac") ? "lib" + n + ".dylib" : "lib" + n + ".so";
	c.push_back(file);
	if (!yenv.empty()) c.push_back(yenv + file);
	c.push_back(n); // whatever the system loader makes of the bare name
	return c;
}
#ifndef _WIN32
// libfoo.so is a development symlink; users have libfoo.so.6: look for the highest version in the usual places
std::string versionedSo(const std::string &n) {
	std::vector<std::string> dirs = {"/lib", "/usr/lib", "/lib64", "/usr/lib64", "/usr/local/lib", "/lib/x86_64-linux-gnu", "/usr/lib/x86_64-linux-gnu", "/lib/aarch64-linux-gnu", "/usr/lib/aarch64-linux-gnu"};
	const std::string yenv = yenvDir();
	if (!yenv.empty()) dirs.push_back(yenv + "/lib");
	std::string best, prefix = "lib" + n + ".so.";
	for (auto &d : dirs) {
		std::error_code ec;
		for (auto it = std::filesystem::directory_iterator(d, ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
			std::string f = it->path().filename().string();
			if (f.compare(0, prefix.size(), prefix) == 0 && f > best.substr(best.rfind('/') == std::string::npos ? 0 : best.rfind('/') + 1))
				best = d + "/" + f;
		}
	}
	return best;
}
#endif
bool tryOpen(const std::string &file, LibH &out) {
#ifdef _WIN32
	HMODULE m = LoadLibraryA(file.c_str());
	if (m) { out.h = (void *)m; out.name = file; return true; }
#else
	void *m = dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL);
	if (m) { out.h = m; out.name = file; return true; }
#endif
	return false;
}
bool openAny(const std::vector<std::string> &alts, LibH &out, std::string &tried) {
	for (auto &a : alts) {
		auto hit = g_libs.find(a);
		if (hit != g_libs.end()) { out = hit->second; return true; }
		for (auto &cand : candidates(a)) {
			tried += (tried.empty() ? "" : ", ") + cand;
			if (tryOpen(cand, out)) { g_libs[a] = out; return true; }
		}
#ifndef _WIN32
		if (a != "c" && a != "m" && a.find('/') == std::string::npos && !endsWith(a, ".so") && a.find(".so.") == std::string::npos) {
			std::string v = versionedSo(a);
			if (!v.empty()) {
				tried += ", " + v;
				if (tryOpen(v, out)) { g_libs[a] = out; return true; }
			}
		}
		if (a == "c" || a == "m") { // a C runtime without a file of its own: the process has the symbols
			out.dflt = true;
			out.name = "(process)";
			g_libs[a] = out;
			return true;
		}
#endif
	}
	return false;
}
void *findSym(const LibH &l, const char *s) {
#ifdef _WIN32
	return (void *)GetProcAddress((HMODULE)l.h, s);
#else
	return dlsym(l.dflt ? RTLD_DEFAULT : l.h, s);
#endif
}

// ------------------------------------------------------------------ declarations
struct Foreign {
	ffi::Sig sig;
	void *fn = nullptr;
	void *freeFn = nullptr; // `-> owned_str free "name"`
	std::string libName;
	// The threads whose `extern` block bound this declaration (0: a block that ran outside any Thread.start thread). A declaration that only threads bound is pinned to them: a call from another
	// thread is a ThreadAffinityError; one that was also bound outside a thread (a top-level block, the main program) is free to use anywhere.
	std::map<int, std::string> openedBy;
#ifdef YLANG_HAVE_FFI
	ffi_cif cif;
	std::vector<ffi_type *> argT;
	ffi_type *retT = &ffi_type_void;
#endif
};
std::unordered_map<uint64_t, std::shared_ptr<Foreign>> g_foreign;
thread_local int g_errno = 0;

[[noreturn]] void fail(const std::string &msg, int l, int c, const std::string &help = "") {
	FFIError e(msg, l, c);
	if (!help.empty()) e.help(help);
	throw e;
}
const Value &deref(const Value &v) {
	const Value *p = &v;
	while (p->type == ValueType::REFERENCE && p->get_ptr_safe()) p = p->get_ptr_safe();
	return *p;
}
const char *what(const Value &v) {
	switch (v.type) {
	case ValueType::NONE: return "None";
	case ValueType::INT: return "an int";
	case ValueType::FLOAT: return "a float";
	case ValueType::STRING: return "a str";
	case ValueType::BOOL: return "a bool";
	case ValueType::BYTES: return "bytes";
	case ValueType::LIST: return "a list";
	case ValueType::FIXED: return fwName(fwKind(v));
	default: return "a value of another type";
	}
}

// ------------------------------------------------------------------ extern structs
struct StructReg {
	ffi::SInfo info;
	Value classVal; // the class `extern struct` defined: results are made by calling it
#ifdef YLANG_HAVE_FFI
	ffi_type tp;
	std::vector<ffi_type *> els;
	bool built = false;
#endif
};
std::map<std::string, std::unique_ptr<StructReg>> g_structs;
StructReg *findStruct(const std::string &n) {
	auto it = g_structs.find(n);
	return it == g_structs.end() ? nullptr : it->second.get();
}
Interpreter *g_in = nullptr;

// runs `fn(args)` on a VM of its own (the callee may be user code that raises: the caller decides what to do with the error)
Value callVM(const Value &fn, const std::vector<Value> &args, int l, int c) {
	static std::unique_ptr<VM> cached;
	static bool busy = false;
	auto setup = [&](VM &vm) {
		vm.globals = g_in->env;
		vm.methodResolver = [](MethodCallExpr *e) { return g_in->Resolve_methods(e); };
		vm.importResolver = [](std::string lib, std::vector<std::string> sym, std::shared_ptr<Env> te) { g_in->resolveImport(lib, sym, te); };
	};
	std::unique_ptr<VM> temp;
	VM *vm;
	bool owner = false;
	if (!cached) {
		cached = std::make_unique<VM>();
		setup(*cached);
	}
	if (busy) { // a callback that calls C that calls back: the outer run owns the cached VM
		temp = std::make_unique<VM>();
		setup(*temp);
		vm = temp.get();
	} else {
		vm = cached.get();
		busy = owner = true;
	}
	struct Release {
		bool *flag, own;
		~Release() { if (own) *flag = false; }
	} rel{&busy, owner};
	Chunk ch;
	ch.write(OpCode::OP_CALL, l, c);
	ch.write((uint8_t)args.size(), l, c);
	ch.write(OpCode::OP_RETURN, l, c);
	vm->stack.clear();
	for (auto &a : args) vm->stack.push_back(a);
	vm->stack.push_back(fn);
	try {
		vm->run(ch);
	} catch (...) {
		if (vm == cached.get()) cached.reset(); // a VM that unwound an error is not reusable: frames and the stack are mid-call
		throw;
	}
	Value r = vm->stack.empty() ? Value::None() : vm->stack.back();
	vm->stack.clear();
	return r;
}

#ifdef YLANG_HAVE_FFI
ffi_type *fixedFfi(uint8_t fw) {
	switch (fw) {
	case FW_I8: return &ffi_type_sint8;
	case FW_I16: return &ffi_type_sint16;
	case FW_I32: return &ffi_type_sint32;
	case FW_I64: return &ffi_type_sint64;
	case FW_U8: return &ffi_type_uint8;
	case FW_U16: return &ffi_type_uint16;
	case FW_U32: return &ffi_type_uint32;
	case FW_U64: return &ffi_type_uint64;
	case FW_F32: return &ffi_type_float;
	case FW_F64: return &ffi_type_double;
	default: return &ffi_type_pointer;
	}
}
ffi_type *structFfi(StructReg &r) {
	if (r.built) return &r.tp;
	r.els.clear();
	for (auto &f : r.info.fields) {
		ffi_type *et = &ffi_type_pointer;
		if (f.t.k == ffi::K::Fixed) et = fixedFfi(f.t.fw);
		else if (f.t.k == ffi::K::Bool) et = &ffi_type_uint8;
		else if (f.t.k == ffi::K::Struct) et = structFfi(*findStruct(f.t.name));
		for (size_t k = 0; k < (f.count ? f.count : 1); k++) r.els.push_back(et);
	}
	r.els.push_back(nullptr);
	std::memset(&r.tp, 0, sizeof r.tp);
	r.tp.type = FFI_TYPE_STRUCT;
	r.tp.elements = r.els.data();
	r.built = true;
	return &r.tp;
}
ffi_type *ffiOf(const ffi::Type &t, bool asParam) {
	if (asParam && t.ref) return &ffi_type_pointer;
	switch (t.k) {
	case ffi::K::Void: return &ffi_type_void;
	case ffi::K::Fixed: return fixedFfi(t.fw);
	case ffi::K::Bool: return &ffi_type_uint8;
	case ffi::K::Struct: return structFfi(*findStruct(t.name));
	default: return &ffi_type_pointer;
	}
}
#endif

void checkType(const ffi::Sig &s, const ffi::Type &t, bool byValueOk, const std::string &what_, int l, int c) {
	std::string who = "extern " + s.symbol + "(): " + what_;
	if (t.k == ffi::K::Struct) {
		StructReg *r = findStruct(t.name);
		if (!r) fail(who + " uses the struct '" + t.name + "', which no `extern struct` declared before this block", l, c);
		if (!t.ref && r->info.opaque) fail(who + ": '" + t.name + "' is an opaque struct: only a ptr to it exists", l, c);
		if (!t.ref && (r->info.pack || r->info.alignAttr)) fail(who + ": the packed or aligned struct '" + t.name + "' can only be passed by address (@" + t.name + ")", l, c);
		(void)byValueOk;
	}
	if (t.k == ffi::K::Callback) {
		for (auto &p : t.cbParams)
			if (p.k != ffi::K::Fixed && p.k != ffi::K::Bool && p.k != ffi::K::Ptr && p.k != ffi::K::Str)
				fail(who + ": a callback parameter of type " + p.text + " is not supported", l, c, "callbacks take scalars, bool, ptr and str");
	}
}
void checkSig(const ffi::Sig &s, int l, int c) {
	if (!s.problems.empty()) {
		auto &p = s.problems[0];
		fail("extern " + s.symbol + "(): " + p.msg, l, c, p.help);
	}
	for (auto &p : s.params) checkType(s, p.second, true, "parameter '" + p.first + "'", l, c);
	checkType(s, s.ret, true, "the result", l, c);
}

Value bindForeign(const std::vector<Value> &args, int l, int c) {
	if (args.size() != 2 || deref(args[0]).type != ValueType::INT || deref(args[1]).type != ValueType::STRING)
		fail("__ffi_bind is internal: it is written by `extern` blocks", l, c);
	uint64_t h = (uint64_t)deref(args[0]).iVal;
	const std::string &key = deref(args[1]).asString();
	auto f = std::make_shared<Foreign>();
	auto prev = g_foreign.find(h);
	if (prev != g_foreign.end()) f->openedBy = prev->second->openedBy; // the same declaration bound again (by another thread, or the same one)
	f->openedBy[concThreadId()] = concThreadName();
	if (!ffi::parseKey(key, f->sig)) fail("a damaged extern declaration", l, c);
	checkSig(f->sig, l, c);
#ifndef YLANG_HAVE_FFI
	fail("this ymm was built without FFI support: `extern` needs libffi at build time", l, c, "install libffi (libffi-dev, brew install libffi) and rebuild ymm; cmake -DYLANG_FFI=ON makes the build fail when it is missing");
#else
	{
		std::string et, em;
		void *sym = nullptr;
		if (f->sig.symbol.empty()) { // an empty block: the library is all it loads
			LibH lib;
			std::string tried;
			if (!openAny(f->sig.libs, lib, tried)) {
				std::string names;
				for (auto &n : f->sig.libs) names += (names.empty() ? "" : " | ") + n;
				throw ImportError("extern: cannot load the library '" + names + "' (tried: " + tried + ")", l, c);
			}
			return Value::Int((long long)h);
		}
		if (!ffi::resolveSymbol(f->sig.libs, f->sig.symbol, &sym, et, em)) throw ImportError(em, l, c);
		f->fn = sym;
	}
	if (f->sig.ret.k == ffi::K::OwnedStr) {
		std::string fr = f->sig.freeName.empty() ? "free" : f->sig.freeName;
		f->freeFn = ffi::freeFunction(f->sig.libs, fr);
		if (!f->freeFn) throw ImportError("extern: the free function '" + fr + "' for the owned_str result of " + f->sig.symbol + "() was not found", l, c);
	}
	for (auto &p : f->sig.params) f->argT.push_back(ffiOf(p.second, true));
	f->retT = ffiOf(f->sig.ret, false);
	if (!f->sig.varargs) { // a variadic function is prepared per call (its argument types are the call's)
		if (ffi_prep_cif(&f->cif, FFI_DEFAULT_ABI, (unsigned)f->argT.size(), f->retT, f->argT.data()) != FFI_OK)
			fail("extern " + f->sig.symbol + "(): libffi cannot describe this signature", l, c);
	}
	auto sizeCheck = [&](const ffi::Type &t) {
		if (t.k == ffi::K::Struct && !t.ref) {
			StructReg *r = findStruct(t.name);
			if (r->tp.size != r->info.size)
				fail("extern " + f->sig.symbol + "(): the C layout of '" + t.name + "' computed by libffi (" + std::to_string(r->tp.size) + " bytes) differs from the declared one (" + std::to_string(r->info.size) + " bytes)", l, c);
		}
	};
	for (auto &p : f->sig.params) sizeCheck(p.second);
	sizeCheck(f->sig.ret);
	g_foreign[h] = f;
	return Value::Int((long long)h);
#endif
}

struct Slot {
	alignas(16) unsigned char b[16] = {0};
	std::vector<unsigned char> arr; // a copied-in list
	Value *target = nullptr;		  // `@x`: where the result goes back to
};

template <class T> void put(Slot &s, T v) { std::memcpy(s.b, &v, sizeof v); }

void storeFixed(Slot &s, uint8_t fw, const Value &v0, const std::string &who, int l, int c) {
	const Value &v = deref(v0);
	auto bad = [&]() { fail(who + " needs " + (fwIsFloat(fw) ? "a number" : "an integer") + " (" + fwName(fw) + "), got " + what(v), l, c); };
	if (fwIsFloat(fw)) {
		double d;
		if (v.type == ValueType::FIXED && fwKind(v) != FW_PTR) d = fwIsFloat(fwKind(v)) ? v.fVal : (double)fixedInt(v);
		else if (v.type == ValueType::FLOAT) d = v.fVal;
		else if (v.type == ValueType::INT) d = (double)v.iVal;
		else { bad(); return; }
		if (fw == FW_F32) put<float>(s, (float)d);
		else put<double>(s, d);
		return;
	}
	y_i128 x;
	if (v.type == ValueType::FIXED && !fwIsFloat(fwKind(v)) && fwKind(v) != FW_PTR) x = fixedInt(v);
	else if (v.type == ValueType::INT) x = v.iVal;
	else { bad(); return; }
	if (!fwFits(fw, x))
		throw OverflowError(who + " = " + fwI128ToString(x) + " does not fit " + fwRangeText(fw), l, c);
	switch (fw) {
	case FW_I8: put<int8_t>(s, (int8_t)x); break;
	case FW_I16: put<int16_t>(s, (int16_t)x); break;
	case FW_I32: put<int32_t>(s, (int32_t)x); break;
	case FW_I64: put<int64_t>(s, (int64_t)x); break;
	case FW_U8: put<uint8_t>(s, (uint8_t)x); break;
	case FW_U16: put<uint16_t>(s, (uint16_t)x); break;
	case FW_U32: put<uint32_t>(s, (uint32_t)x); break;
	default: put<uint64_t>(s, (uint64_t)x); break;
	}
}

Value loadFixed(uint8_t fw, const unsigned char *p) {
	switch (fw) {
	case FW_I8: { int8_t v; std::memcpy(&v, p, 1); return Value::Fixed(fw, v); }
	case FW_I16: { int16_t v; std::memcpy(&v, p, 2); return Value::Fixed(fw, v); }
	case FW_I32: { int32_t v; std::memcpy(&v, p, 4); return Value::Fixed(fw, v); }
	case FW_I64: { int64_t v; std::memcpy(&v, p, 8); return Value::Fixed(fw, v); }
	case FW_U8: { uint8_t v; std::memcpy(&v, p, 1); return Value::Fixed(fw, v); }
	case FW_U16: { uint16_t v; std::memcpy(&v, p, 2); return Value::Fixed(fw, v); }
	case FW_U32: { uint32_t v; std::memcpy(&v, p, 4); return Value::Fixed(fw, v); }
	case FW_U64: { uint64_t v; std::memcpy(&v, p, 8); return Value::Fixed(fw, (long long)v); }
	case FW_F32: { float v; std::memcpy(&v, p, 4); return Value::FixedFloat(fw, v); }
	case FW_F64: { double v; std::memcpy(&v, p, 8); return Value::FixedFloat(fw, v); }
	default: { uint64_t v; std::memcpy(&v, p, sizeof v); return Value::Fixed(FW_PTR, (long long)v); }
	}
}
size_t fixedSize(uint8_t fw) { return fw == FW_PTR ? sizeof(void *) : (size_t)fwBits(fw) / 8; }

Value strResult(const char *p, size_t n, const Foreign &f, int l, int c) {
	std::vector<uint8_t> d((const uint8_t *)p, (const uint8_t *)p + n);
	long long bad = bytesBadUtf8(d);
	if (bad >= 0) throw ValueError(ffi::msgBadUtf8(f.sig.symbol, bad), l, c);
	return Value::String(std::string(p, n));
}

// ---- structs: instances of the class `extern struct` made <-> C bytes
void packStruct(StructReg &r, const Value &v0, unsigned char *dst, const std::string &who, int l, int c);
void storeElem(const ffi::Type &t, const Value &v0, unsigned char *dst, const std::string &who, int l, int c) {
	const Value &v = deref(v0);
	Slot tmp;
	switch (t.k) {
	case ffi::K::Fixed: storeFixed(tmp, t.fw, v, who, l, c); std::memcpy(dst, tmp.b, fixedSize(t.fw)); break;
	case ffi::K::Bool:
		if (v.type != ValueType::BOOL) fail(who + " needs a bool, got " + what(v), l, c);
		*dst = v.bVal ? 1 : 0;
		break;
	case ffi::K::Ptr: {
		if (v.type != ValueType::FIXED || fwKind(v) != FW_PTR) fail(who + " needs a ptr, got " + what(v), l, c);
		uint64_t u = (uint64_t)v.iVal;
		std::memcpy(dst, &u, sizeof u);
		break;
	}
	case ffi::K::Struct: packStruct(*findStruct(t.name), v, dst, who, l, c); break;
	default: fail(who + ": the field type " + t.text + " is not supported", l, c);
	}
}
void packStruct(StructReg &r, const Value &v0, unsigned char *dst, const std::string &who, int l, int c) {
	const Value &v = deref(v0);
	if (v.type != ValueType::INSTANCE) fail(who + " needs a " + r.info.name + ", got " + what(v), l, c);
	auto *inst = static_cast<InstanceObject *>(v.ref.get());
	bool ok = false;
	for (auto *k : inst->klass->mro)
		if (k->name == r.info.name) ok = true;
	if (!ok) fail(who + " needs a " + r.info.name + ", got an instance of " + inst->klass->name, l, c);
	for (auto &f : r.info.fields) {
		auto it = inst->fields.find(f.name);
		if (it == inst->fields.end()) fail(who + ": the " + r.info.name + " has no field '" + f.name + "'", l, c);
		const Value &fv = deref(it->second);
		std::string w = who + " field '" + f.name + "'";
		if (f.count) {
			if (fv.type != ValueType::LIST) fail(w + " needs a list of " + std::to_string(f.count) + ", got " + what(fv), l, c);
			auto *lo = static_cast<ListObject *>(fv.ref.get());
			if (lo->elements.size() != f.count) throw ValueError(w + " needs exactly " + std::to_string(f.count) + " elements, has " + std::to_string(lo->elements.size()), l, c);
			for (size_t k = 0; k < f.count; k++) storeElem(f.t, lo->elements[k], dst + f.off + k * f.size, w, l, c);
		} else
			storeElem(f.t, fv, dst + f.off, w, l, c);
	}
}
Value unpackStruct(StructReg &r, const unsigned char *src, int l, int c);
Value loadElem(const ffi::Type &t, const unsigned char *src, int l, int c) {
	switch (t.k) {
	case ffi::K::Fixed: return loadFixed(t.fw, src);
	case ffi::K::Bool: return Value::Bool(*src != 0);
	case ffi::K::Ptr: return loadFixed(FW_PTR, src);
	case ffi::K::Struct: return unpackStruct(*findStruct(t.name), src, l, c);
	default: return Value::None();
	}
}
std::vector<Value> structValues(StructReg &r, const unsigned char *src, int l, int c) {
	std::vector<Value> vals;
	for (auto &f : r.info.fields) {
		if (f.count) {
			std::vector<Value> el;
			for (size_t k = 0; k < f.count; k++) el.push_back(loadElem(f.t, src + f.off + k * f.size, l, c));
			vals.push_back(Value::List(el));
		} else
			vals.push_back(loadElem(f.t, src + f.off, l, c));
	}
	return vals;
}
Value unpackStruct(StructReg &r, const unsigned char *src, int l, int c) {
	return callVM(r.classVal, structValues(r, src, l, c), l, c);
}
// `@Vec2`: the bytes the callee wrote go back into the very object the program passed
void unpackInto(StructReg &r, const Value &target, const unsigned char *src, int l, int c) {
	const Value &v = deref(target);
	if (v.type != ValueType::INSTANCE) return;
	auto *inst = static_cast<InstanceObject *>(v.ref.get());
	auto vals = structValues(r, src, l, c);
	for (size_t k = 0; k < r.info.fields.size(); k++) inst->fields[r.info.fields[k].name] = vals[k];
}

#ifdef YLANG_HAVE_FFI
// ---- callbacks: a libffi closure that calls a y-- function
thread_local std::exception_ptr g_pending; // an error raised in a callback: C cannot unwind it, the foreign call rethrows it when it returns
struct CbClosure {
	ffi_closure *cl = nullptr;
	void *code = nullptr;
	ffi_cif cif;
	std::vector<ffi_type *> at;
	ffi_type *rt = &ffi_type_void;
	ffi::Type spec;
	Value fn;
	std::string name;
	std::thread::id owner;
	bool released = false;
};
void cbTrampoline(ffi_cif *, void *ret, void **args, void *user) {
	CbClosure &cb = *static_cast<CbClosure *>(user);
	if (std::this_thread::get_id() != cb.owner) {
		std::cout.flush();
		std::fflush(stdout);
		std::fprintf(stderr, "FFIError: the callback '%s' was called from a thread that does not own the interpreter\n  help: only the thread that called the foreign function may run y-- code; let the library's thread queue the data and poll it from the program\n", cb.name.c_str());
		std::fflush(stderr);
		std::abort();
	}
	if (cb.spec.cbRet && cb.spec.cbRet->k != ffi::K::Void) std::memset(ret, 0, sizeof(ffi_arg)); // an error below leaves C a zero
	if (g_pending) return; // an earlier callback of this call failed: the first error is the one that is reported
	try {
		std::vector<Value> av;
		for (size_t i = 0; i < cb.spec.cbParams.size(); i++) {
			const ffi::Type &t = cb.spec.cbParams[i];
			switch (t.k) {
			case ffi::K::Fixed: av.push_back(loadFixed(t.fw, (const unsigned char *)args[i])); break;
			case ffi::K::Bool: av.push_back(Value::Bool(*(const uint8_t *)args[i] != 0)); break;
			case ffi::K::Ptr: av.push_back(loadFixed(FW_PTR, (const unsigned char *)args[i])); break;
			case ffi::K::Str: {
				const char *cs = *(const char *const *)args[i];
				if (!cs) { av.push_back(Value::None()); break; }
				av.push_back(Value::String(cs));
				break;
			}
			default: break;
			}
		}
		Value r = callVM(cb.fn, av, 0, 0);
		const ffi::Type &rt = *cb.spec.cbRet;
		const Value &v = deref(r);
		auto wrong = [&]() { throw TypeError("the callback '" + cb.name + "' must return " + rt.text + ", got " + what(v), 0, 0); };
		switch (rt.k) {
		case ffi::K::Void: break;
		case ffi::K::Fixed: {
			Slot tmp;
			storeFixed(tmp, rt.fw, v, "the callback '" + cb.name + "' result", 0, 0);
			if (rt.fw == FW_F32 || rt.fw == FW_F64) std::memcpy(ret, tmp.b, fixedSize(rt.fw));
			else if (fwIsSigned(rt.fw)) {
				int64_t x = 0;
				switch (rt.fw) { case FW_I8: x = *(int8_t *)tmp.b; break; case FW_I16: x = *(int16_t *)tmp.b; break; case FW_I32: x = *(int32_t *)tmp.b; break; default: x = *(int64_t *)tmp.b; }
				*(ffi_sarg *)ret = (ffi_sarg)x;
			} else {
				uint64_t x = 0;
				switch (rt.fw) { case FW_U8: x = *(uint8_t *)tmp.b; break; case FW_U16: x = *(uint16_t *)tmp.b; break; case FW_U32: x = *(uint32_t *)tmp.b; break; default: x = *(uint64_t *)tmp.b; }
				*(ffi_arg *)ret = (ffi_arg)x;
			}
			break;
		}
		case ffi::K::Bool:
			if (v.type != ValueType::BOOL) wrong();
			*(ffi_arg *)ret = v.bVal ? 1 : 0;
			break;
		case ffi::K::Ptr:
			if (v.type == ValueType::NONE && rt.nullable) { *(void **)ret = nullptr; break; }
			if (v.type != ValueType::FIXED || fwKind(v) != FW_PTR) wrong();
			*(void **)ret = (void *)(uintptr_t)v.iVal;
			break;
		default: wrong();
		}
	} catch (...) {
		g_pending = std::current_exception();
	}
}
std::shared_ptr<CbClosure> makeClosure(const Value &fn, const ffi::Type &spec, int l, int c) {
	auto cb = std::make_shared<CbClosure>();
	cb->spec = spec;
	cb->fn = fn;
	cb->owner = std::this_thread::get_id();
	const std::string fname = fn.type == ValueType::FUNCTION && fn.ref ? static_cast<FunctionObject *>(fn.ref.get())->name : "";
	cb->name = fname.empty() ? "function" : fname;
	for (auto &p : spec.cbParams) cb->at.push_back(p.k == ffi::K::Str ? &ffi_type_pointer : ffiOf(p, false));
	cb->rt = spec.cbRet ? ffiOf(*spec.cbRet, false) : &ffi_type_void;
	cb->cl = (ffi_closure *)ffi_closure_alloc(sizeof(ffi_closure), &cb->code);
	if (!cb->cl) fail("cannot allocate a callback trampoline (the system refuses executable memory)", l, c);
	if (ffi_prep_cif(&cb->cif, FFI_DEFAULT_ABI, (unsigned)cb->at.size(), cb->rt, cb->at.data()) != FFI_OK ||
		 ffi_prep_closure_loc(cb->cl, &cb->cif, cbTrampoline, cb.get(), cb->code) != FFI_OK) {
		ffi_closure_free(cb->cl);
		cb->cl = nullptr;
		fail("libffi cannot describe this callback", l, c);
	}
	return cb;
}
void freeClosure(CbClosure &cb) {
	if (cb.cl && !cb.released) ffi_closure_free(cb.cl);
	cb.released = true;
	cb.cl = nullptr;
}
std::vector<std::shared_ptr<CbClosure>> g_forever;		   // trampolines of a bare function passed to a `retained` parameter in dynamic mode: they live until the program ends
std::map<uintptr_t, std::shared_ptr<CbClosure>> g_cbObjects; // made by Ffi.callback, until release()
bool isFnValue(const Value &v) { return v.type == ValueType::FUNCTION || v.type == ValueType::NATIVE_FUNCTION; }
#endif

#ifdef YLANG_HAVE_FFI
Value callForeign(const std::vector<Value> &args, int l, int c) {
	uint64_t h = (uint64_t)deref(args[0]).iVal;
	auto it = g_foreign.find(h);
	if (it == g_foreign.end()) fail("the extern declaration was not bound: its `extern` block has not run yet", l, c);
	Foreign &f = *it->second;
	if (!f.openedBy.count(0) && !f.openedBy.count(concThreadId()))
	{ // every thread whose `extern` block bound this declaration (two blocks with the same text share it), not only the first
		std::string who;
		for (auto &kv : f.openedBy) who += (who.empty() ? "" : " and ") + kv.second;
		throw ThreadAffinityError("extern " + f.sig.symbol + "() was opened in " + who + " and is pinned to " + (f.openedBy.size() == 1 ? "it" : "them") + "; it was called from " + concThreadName(), l, c);
	}
	const auto &P = f.sig.params;
	size_t nargs = args.size() - 1;
	bool var = f.sig.varargs;
	if (!var && nargs != P.size()) fail("extern " + f.sig.symbol + "() takes " + std::to_string(P.size()) + " arguments, got " + std::to_string(nargs), l, c);
	std::vector<Slot> slots(nargs);
	std::vector<void *> av(nargs);
	struct Temp { // trampolines of this call: freed when it returns (a synchronous callback)
		std::vector<std::shared_ptr<CbClosure>> cbs;
		~Temp() { for (auto &c : cbs) freeClosure(*c); }
	} temp;
	g_pending = nullptr;
	std::vector<ffi_type *> varT;
	std::vector<const Value *> keep(nargs); // dereferenced arguments, alive for the call
	for (size_t i = 0; i < nargs; i++) {
		const Value &raw = args[i + 1];
		const Value &v = deref(raw);
		keep[i] = &v;
		Slot &s = slots[i];
		if (i >= P.size()) { // a variadic argument: its own type decides (a plain int is int64, a plain float float64)
			if (v.type == ValueType::FIXED && fwKind(v) != FW_PTR) {
				uint8_t k = fwKind(v);
				// C promotes the small kinds to int and float to double
				if (fwIsFloat(k)) { put<double>(s, v.fVal); varT.push_back(&ffi_type_double); }
				else if (fwBits(k) < 32) { put<int32_t>(s, (int32_t)v.iVal); varT.push_back(&ffi_type_sint32); }
				else if (fwBits(k) == 32) { if (fwIsSigned(k)) put<int32_t>(s, (int32_t)v.iVal); else put<uint32_t>(s, (uint32_t)v.iVal); varT.push_back(fixedFfi(k)); }
				else { put<int64_t>(s, v.iVal); varT.push_back(fixedFfi(k)); }
			} else if (v.type == ValueType::FIXED) { put<uint64_t>(s, (uint64_t)v.iVal); varT.push_back(&ffi_type_pointer); }
			else if (v.type == ValueType::INT) { put<int64_t>(s, v.iVal); varT.push_back(&ffi_type_sint64); }
			else if (v.type == ValueType::FLOAT) { put<double>(s, v.fVal); varT.push_back(&ffi_type_double); }
			else if (v.type == ValueType::BOOL) { put<int32_t>(s, v.bVal ? 1 : 0); varT.push_back(&ffi_type_sint32); }
			else if (v.type == ValueType::STRING) { const char *cs = v.asString().c_str(); put<const char *>(s, cs); varT.push_back(&ffi_type_pointer); }
			else if (v.type == ValueType::NONE) { put<void *>(s, nullptr); varT.push_back(&ffi_type_pointer); }
			else fail("extern " + f.sig.symbol + "(): a variadic argument must be a number, a bool, a str, a ptr or None, got " + what(v), l, c);
			av[i] = s.b;
			continue;
		}
		const ffi::Type &t = P[i].second;
		const std::string &pn = P[i].first;
		if (t.ref) { // `@T`: the current value goes in, the callee writes, the new value is stored back
			if (raw.type != ValueType::REFERENCE || !raw.get_ptr_safe())
				fail("extern " + f.sig.symbol + "(): parameter '" + pn + "' is an out-parameter: pass a variable written `@name`", l, c);
			Value *target = raw.get_ptr_safe();
			s.target = target;
			if (t.k == ffi::K::List) {
				// copied below with the other lists; the array's address is the argument
			} else if (t.k == ffi::K::Struct) {
				StructReg *sr = findStruct(t.name);
				s.arr.assign(sr->info.size + 16, 0);
				packStruct(*sr, *target, s.arr.data(), "extern " + f.sig.symbol + "(): parameter '" + pn + "'", l, c);
				put<void *>(s, s.arr.data());
				av[i] = s.b;
				continue;
			} else {
				Slot tmp;
				if (t.k == ffi::K::Fixed) storeFixed(tmp, t.fw, *target, "extern " + f.sig.symbol + "(): parameter '" + pn + "'", l, c);
				else if (t.k == ffi::K::Bool) put<uint8_t>(tmp, target->type == ValueType::BOOL && target->bVal ? 1 : 0);
				else if (t.k == ffi::K::Ptr) put<uint64_t>(tmp, target->type == ValueType::FIXED ? (uint64_t)target->iVal : 0);
				else fail("extern " + f.sig.symbol + "(): an out-parameter of type " + t.text + " is not supported", l, c);
				s.arr.assign(tmp.b, tmp.b + 16);
				put<void *>(s, s.arr.data());
				av[i] = s.b;
				continue;
			}
		}
		switch (t.k) {
		case ffi::K::Fixed: storeFixed(s, t.fw, v, "extern " + f.sig.symbol + "(): parameter '" + pn + "'", l, c); break;
		case ffi::K::Bool:
			if (v.type != ValueType::BOOL) fail("extern " + f.sig.symbol + "(): parameter '" + pn + "' needs a bool, got " + what(v), l, c);
			put<uint8_t>(s, v.bVal ? 1 : 0);
			break;
		case ffi::K::Str:
			if (v.type == ValueType::NONE && t.nullable) { put<void *>(s, nullptr); break; }
			if (v.type != ValueType::STRING) fail("extern " + f.sig.symbol + "(): parameter '" + pn + "' needs a str, got " + what(v), l, c);
			if (v.asString().find('\0') != std::string::npos) throw ValueError(ffi::msgNul(f.sig.symbol, pn), l, c);
			put<const char *>(s, v.asString().c_str());
			break;
		case ffi::K::Bytes:
			if (v.type != ValueType::BYTES) fail("extern " + f.sig.symbol + "(): parameter '" + pn + "' needs bytes, got " + what(v), l, c);
			put<void *>(s, static_cast<BytesObject *>(v.ref.get())->data.data());
			break;
		case ffi::K::Ptr:
			if (v.type == ValueType::NONE && t.nullable) { put<uint64_t>(s, 0); break; }
			if (v.type != ValueType::FIXED || fwKind(v) != FW_PTR) fail("extern " + f.sig.symbol + "(): parameter '" + pn + "' needs a ptr" + (t.nullable ? " or None" : "") + ", got " + what(v), l, c);
			put<uint64_t>(s, (uint64_t)v.iVal);
			break;
		case ffi::K::List: {
			if (v.type != ValueType::LIST) fail("extern " + f.sig.symbol + "(): parameter '" + pn + "' needs a list, got " + what(v), l, c);
			auto *lo = static_cast<ListObject *>(v.ref.get());
			const ffi::Type &et = *t.elem;
			size_t es = et.k == ffi::K::Bool ? 1 : fixedSize(et.fw);
			s.arr.assign(es * lo->elements.size() + 1, 0);
			for (size_t k = 0; k < lo->elements.size(); k++) {
				Slot tmp;
				const Value &ev = deref(lo->elements[k]);
				if (et.k == ffi::K::Bool) put<uint8_t>(tmp, ev.type == ValueType::BOOL && ev.bVal ? 1 : 0);
				else storeFixed(tmp, et.fw, ev, "extern " + f.sig.symbol + "(): parameter '" + pn + "' element " + std::to_string(k), l, c);
				std::memcpy(s.arr.data() + k * es, tmp.b, es);
			}
			put<void *>(s, s.arr.data());
			if (t.ref) s.target = const_cast<Value *>(&v); // copied back after the call
			break;
		}
		case ffi::K::Struct: { // by value: the bytes themselves are the argument
			StructReg *sr = findStruct(t.name);
			s.arr.assign(sr->info.size + 16, 0);
			packStruct(*sr, v, s.arr.data(), "extern " + f.sig.symbol + "(): parameter '" + pn + "'", l, c);
			av[i] = s.arr.data();
			continue;
		}
		case ffi::K::Callback: {
			if (v.type == ValueType::FIXED && fwKind(v) == FW_PTR && t.retained) { put<uint64_t>(s, (uint64_t)v.iVal); break; } // made by Ffi.callback
			if (v.type == ValueType::NONE && t.retained) { put<uint64_t>(s, 0); break; }
			if (!isFnValue(v)) fail("extern " + f.sig.symbol + "(): parameter '" + pn + "' needs a function" + (t.retained ? " or the pointer of an Ffi.callback" : "") + ", got " + what(v), l, c);
			auto cb = makeClosure(v, t, l, c);
			if (t.retained) g_forever.push_back(cb);
			else temp.cbs.push_back(cb);
			put<void *>(s, cb->code);
			break;
		}
		default: fail("extern " + f.sig.symbol + "(): the parameter type " + t.text + " is not supported", l, c);
		}
		av[i] = s.b;
	}
	ffi_cif varCif;
	ffi_cif *cif = &f.cif;
	std::vector<ffi_type *> all; // must outlive the call: the cif points into it
	if (var) {
		all = f.argT;
		all.insert(all.end(), varT.begin(), varT.end());
		if (ffi_prep_cif_var(&varCif, FFI_DEFAULT_ABI, (unsigned)P.size(), (unsigned)all.size(), f.retT, all.data()) != FFI_OK)
			fail("extern " + f.sig.symbol + "(): libffi cannot describe this call", l, c);
		cif = &varCif;
	}
	union {
		ffi_arg a;
		ffi_sarg s;
		double d;
		float fl;
		void *p;
		unsigned char raw[16];
	} r;
	std::memset(&r, 0, sizeof r);
	StructReg *retStruct = f.sig.ret.k == ffi::K::Struct ? findStruct(f.sig.ret.name) : nullptr;
	std::vector<unsigned char> structRet(retStruct ? retStruct->info.size + 16 : 16);
	void *retBuf = retStruct ? (void *)structRet.data() : (void *)&r;
	if (f.sig.errnoMark) {
#ifdef _WIN32
		SetLastError(0);
#endif
		errno = 0;
	}
	ffi_call(cif, FFI_FN(f.fn), retBuf, av.data());
	if (f.sig.errnoMark) {
#ifdef _WIN32
		g_errno = (int)GetLastError();
#else
		g_errno = errno;
#endif
	}
	if (g_pending) { // a callback raised: the error continues here, in the frame that made the call
		auto e = g_pending;
		g_pending = nullptr;
		std::rethrow_exception(e);
	}
	// out-parameters and copied-back lists
	for (size_t i = 0; i < nargs && i < P.size(); i++) {
		const ffi::Type &t = P[i].second;
		Slot &s = slots[i];
		if (!t.ref || !s.target) continue;
		if (t.k == ffi::K::Struct) {
			unpackInto(*findStruct(t.name), *s.target, s.arr.data(), l, c);
		} else if (t.k == ffi::K::List) {
			auto *lo = static_cast<ListObject *>(s.target->ref.get());
			const ffi::Type &et = *t.elem;
			size_t es = et.k == ffi::K::Bool ? 1 : fixedSize(et.fw);
			for (size_t k = 0; k < lo->elements.size() && (k + 1) * es <= s.arr.size(); k++)
				lo->elements[k] = et.k == ffi::K::Bool ? Value::Bool(s.arr[k * es] != 0) : loadFixed(et.fw, s.arr.data() + k * es);
		} else if (t.k == ffi::K::Fixed || t.k == ffi::K::Ptr) {
			*s.target = loadFixed(t.k == ffi::K::Ptr ? (uint8_t)FW_PTR : t.fw, s.arr.data());
		} else if (t.k == ffi::K::Bool) {
			*s.target = Value::Bool(s.arr[0] != 0);
		}
	}
	const ffi::Type &rt = f.sig.ret;
	switch (rt.k) {
	case ffi::K::Void: return Value::None();
	case ffi::K::Fixed:
		switch (rt.fw) {
		case FW_I8: return Value::Fixed(rt.fw, (int8_t)r.s);
		case FW_I16: return Value::Fixed(rt.fw, (int16_t)r.s);
		case FW_I32: return Value::Fixed(rt.fw, (int32_t)r.s);
		case FW_I64: return Value::Fixed(rt.fw, (int64_t)r.s);
		case FW_U8: return Value::Fixed(rt.fw, (uint8_t)r.a);
		case FW_U16: return Value::Fixed(rt.fw, (uint16_t)r.a);
		case FW_U32: return Value::Fixed(rt.fw, (uint32_t)r.a);
		case FW_U64: return Value::Fixed(rt.fw, (long long)(uint64_t)r.a);
		case FW_F32: return Value::FixedFloat(rt.fw, r.fl);
		default: return Value::FixedFloat(rt.fw, r.d);
		}
	case ffi::K::Struct: return unpackStruct(*retStruct, structRet.data(), l, c);
	case ffi::K::Bool: return Value::Bool((uint8_t)r.a != 0);
	case ffi::K::Ptr: {
		if (!r.p && rt.nullable) return Value::None();
		return Value::Fixed(FW_PTR, (long long)(uintptr_t)r.p);
	}
	case ffi::K::Str:
	case ffi::K::OwnedStr: {
		const char *cs = (const char *)r.p;
		if (!cs) {
			if (rt.nullable) return Value::None();
			throw ValueError(ffi::msgNullResult(f.sig.symbol, rt.text), l, c).help("declare the result `-> str | None` when NULL is a possible answer");
		}
		Value out;
		try {
			out = strResult(cs, std::strlen(cs), f, l, c);
		} catch (...) {
			if (rt.k == ffi::K::OwnedStr && f.freeFn) ((void (*)(void *))f.freeFn)((void *)cs);
			throw;
		}
		if (rt.k == ffi::K::OwnedStr && f.freeFn) ((void (*)(void *))f.freeFn)((void *)cs);
		return out;
	}
	default: fail("extern " + f.sig.symbol + "(): the result type " + rt.text + " is not supported", l, c);
	}
}
#endif

// ------------------------------------------------------------------ raw memory (the Ffi module)
std::map<uintptr_t, size_t> g_allocs;
// Blocks given to Ffi.free are held back, the newest 16 MB of them, before the C library gets them: while an address counts as freed no malloc of foreign
// code can hand it out again (a valid pointer from C was refused as "freed"), and the record stays small. An older one is forgotten and used as given.
std::set<uintptr_t> g_freed;
std::deque<std::pair<uintptr_t, size_t>> g_held;
size_t g_heldBytes = 0;
constexpr size_t kHeldMax = 16u << 20;
void holdFreed(uintptr_t p, size_t n) {
	n += 64; // what the C library needs for the block, about: many tiny blocks count too
	g_held.emplace_back(p, n);
	g_heldBytes += n;
	g_freed.insert(p);
	while (g_heldBytes > kHeldMax) {
		auto [q, m] = g_held.front();
		g_held.pop_front();
		g_heldBytes -= m;
		g_freed.erase(q);
		std::free((void *)q);
	}
}

Value mkPtr(const void *p) { return Value::Fixed(FW_PTR, (long long)(uintptr_t)p); }
uintptr_t needPtr(const Value &v0, const char *fn, int l, int c) {
	const Value &v = deref(v0);
	if (v.type != ValueType::FIXED || fwKind(v) != FW_PTR) throw TypeError(std::string("Ffi.") + fn + "() needs a ptr, got " + what(v), l, c);
	return (uintptr_t)v.iVal;
}
long long needInt(const Value &v0, const char *fn, const char *what_, int l, int c) {
	const Value &v = deref(v0);
	if (v.type == ValueType::INT) return v.iVal;
	if (v.type == ValueType::FIXED && !fwIsFloat(fwKind(v)) && fwKind(v) != FW_PTR) return (long long)fixedInt(v);
	throw TypeError(std::string("Ffi.") + fn + "(): " + what_ + " must be an integer, got " + what(v), l, c);
}
// a pointer from Ffi.alloc is bounds-checked and refused after Ffi.free; one that came from foreign code is not known and is used as given
void checkAccess(uintptr_t p, long long off, size_t n, const char *fn, int l, int c) {
	if (!p) throw NullReferenceError(std::string("Ffi.") + fn + "(): the pointer is NULL", l, c);
	uintptr_t a = p + (uintptr_t)off;
	if (g_freed.count(p)) throw ReferenceError(std::string("Ffi.") + fn + "(): the memory was freed with Ffi.free", l, c);
	auto it = g_allocs.upper_bound(p);
	if (it == g_allocs.begin()) return;
	--it;
	if (p >= it->first && p < it->first + it->second) {
		if (off < 0 || (uintptr_t)off + n > it->second) throw IndexError(std::string("Ffi.") + fn + "(): offset " + std::to_string(off) + " with " + std::to_string(n) + " bytes is outside the " + std::to_string(it->second) + " bytes allocated", l, c);
	}
	(void)a;
}
} // namespace

Value bindStruct(const std::vector<Value> &args, int l, int c) {
	if (args.size() != 3 || deref(args[0]).type != ValueType::INT || deref(args[1]).type != ValueType::STRING)
		fail("__ffi_struct is internal: it is written by `extern struct`", l, c);
	ffi::SInfo si;
	if (!ffi::parseStructKey(deref(args[1]).asString(), si)) fail("a damaged extern struct declaration", l, c);
	ffi::layoutStruct(si, [](const std::string &n) -> const ffi::SInfo * { StructReg *r = findStruct(n); return r ? &r->info : nullptr; });
	if (!si.problems.empty()) fail(si.problems[0].msg, l, c, si.problems[0].help);
	auto r = std::make_unique<StructReg>();
	r->info = si;
	r->classVal = deref(args[2]);
#ifdef YLANG_HAVE_FFI
	std::memset(&r->tp, 0, sizeof r->tp);
#endif
	g_structs[si.name] = std::move(r);
	return deref(args[0]);
}

#ifdef YLANG_HAVE_FFI
ClassObject *cbClass() {
	static std::shared_ptr<ClassObject> cls = [] {
		auto c = std::make_shared<ClassObject>("Callback");
		auto add = [&](const std::string &name, NativeFunc f) { c->methods[name] = ClassObject::MethodInfo{Value::Native(f), AccessLevel::PUBLIC}; };
		auto release = [](const std::vector<Value> &args, int, int) -> Value {
			auto *inst = static_cast<InstanceObject *>(args[0].ref.get());
			auto it = inst->fields.find("pointer");
			if (it == inst->fields.end()) return Value::None();
			uintptr_t code = (uintptr_t)it->second.iVal;
			auto h = g_cbObjects.find(code);
			if (h != g_cbObjects.end()) {
				freeClosure(*h->second);
				g_cbObjects.erase(h);
			}
			it->second = Value::Fixed(FW_PTR, 0);
			return Value::None();
		};
		add("release", release);
		add("__destruct__", release);
		add("__display__", [](const std::vector<Value> &args, int, int) -> Value {
			auto *inst = static_cast<InstanceObject *>(args[0].ref.get());
			return Value::String("Callback(" + fixedToString(inst->fields["pointer"]) + ")");
		});
		return c;
	}();
	return cls.get();
}
#endif
namespace ffi {
bool resolveSymbol(const std::vector<std::string> &libs, const std::string &symbol, void **out, std::string &errType, std::string &errMsg) {
	LibH lib;
	std::string tried;
	if (!openAny(libs, lib, tried)) {
		std::string names;
		for (auto &n : libs) names += (names.empty() ? "" : " | ") + n;
		errType = "ImportError";
		errMsg = "extern: cannot load the library '" + names + "' (tried: " + tried + ")";
		return false;
	}
	if (symbol.empty()) { // an empty block: only the library is loaded
		*out = nullptr;
		return true;
	}
	*out = findSym(lib, symbol.c_str());
	if (!*out) {
		errType = "ImportError";
		errMsg = "extern: the symbol '" + symbol + "' was not found in the library '" + lib.name + "'";
		return false;
	}
	return true;
}
void *freeFunction(const std::vector<std::string> &libs, const std::string &name) {
	std::string et, em;
	void *p = nullptr;
	if (!name.empty() && name != "free" && resolveSymbol(libs, name, &p, et, em)) return p;
	LibH cl;
	std::string tried;
	if (openAny({"c"}, cl, tried)) return findSym(cl, name.empty() ? "free" : name.c_str());
	return nullptr;
}
void setErrno(int e) { g_errno = e; }
int lastErrno() { return g_errno; }
} // namespace ffi

void registerFfiRuntime(Interpreter &in) {
	g_in = &in;
	in.env->set("__ffi_struct", Value::Native([](const std::vector<Value> &args, int l, int c) { return bindStruct(args, l, c); }), false);
	in.env->set("__ffi_bind", Value::Native([](const std::vector<Value> &args, int l, int c) { return bindForeign(args, l, c); }), false);
	in.env->set("__ffi_call", Value::Native([](const std::vector<Value> &args, int l, int c) -> Value {
#ifdef YLANG_HAVE_FFI
		if (args.empty()) fail("__ffi_call is internal: it is written by `extern` blocks", l, c);
		return callForeign(args, l, c);
#else
		fail("this ymm was built without FFI support", l, c);
#endif
	}), false);
	in.modules["Ffi"] = [](std::shared_ptr<Env> env, const std::vector<std::string> &symbols) {
		auto ns = std::make_shared<ClassObject>("Ffi");
		ns->mro.push_back(ns.get());
		auto define = [&](const std::string &name, NativeFunc f) {
			ns->staticFields[name] = Value::Native(f);
			if (symbols.size() == 1 && symbols[0] == "*") {
				env->set(name, Value::Native(f), true);
				return;
			}
			for (const auto &s : symbols)
				if (s == name) {
					env->set(name, Value::Native(f), true);
					break;
				}
		};
		ns->staticFields["null"] = mkPtr(nullptr);
		define("alloc", [](const std::vector<Value> &a, int l, int c) {
			if (a.size() != 1) throw ArgumentError("Ffi.alloc(size)", l, c);
			long long n = needInt(a[0], "alloc", "size", l, c);
			if (n < 0 || n > (1LL << 40)) throw ValueError("Ffi.alloc(): size " + std::to_string(n) + " is not allowed", l, c);
			void *p = std::calloc((size_t)(n ? n : 1), 1);
			if (!p) throw MemoryError("Ffi.alloc(): out of memory", l, c);
			g_allocs[(uintptr_t)p] = (size_t)n;
			return mkPtr(p);
		});
		define("free", [](const std::vector<Value> &a, int l, int c) {
			if (a.size() != 1) throw ArgumentError("Ffi.free(ptr)", l, c);
			uintptr_t p = needPtr(a[0], "free", l, c);
			if (!p) return Value::None();
			auto it = g_allocs.find(p);
			if (it == g_allocs.end()) throw FFIError(g_freed.count(p) ? "Ffi.free(): the memory was already freed" : "Ffi.free(): the pointer did not come from Ffi.alloc", l, c);
			size_t n = it->second;
			g_allocs.erase(it);
			holdFreed(p, n);
			return Value::None();
		});
		define("offset", [](const std::vector<Value> &a, int l, int c) {
			if (a.size() != 2) throw ArgumentError("Ffi.offset(ptr, bytes)", l, c);
			return mkPtr((const void *)(needPtr(a[0], "offset", l, c) + (uintptr_t)needInt(a[1], "offset", "bytes", l, c)));
		});
		define("sizeof", [](const std::vector<Value> &a, int l, int c) {
			if (a.size() != 1 || deref(a[0]).type != ValueType::STRING) throw ArgumentError("Ffi.sizeof(\"int32\")", l, c);
			std::string n = deref(a[0]).asString();
			if (StructReg *r = findStruct(n)) return Value::Fixed(FW_U64, (long long)r->info.size);
			std::string al = ffi::aliasFor(n);
			uint8_t k = fwFromName(al.empty() ? n : al);
			if (k == FW_NONE) throw ValueError("Ffi.sizeof(): '" + n + "' is not a scalar type name", l, c);
			return Value::Fixed(FW_U64, (long long)fixedSize(k));
		});
		for (uint8_t k = FW_I8; k <= FW_PTR; k++) {
			std::string nm = fwName(k);
			define("read_" + nm, [k, nm](const std::vector<Value> &a, int l, int c) {
				if (a.size() != 2) throw ArgumentError("Ffi.read_" + nm + "(ptr, offset)", l, c);
				uintptr_t p = needPtr(a[0], ("read_" + nm).c_str(), l, c);
				long long off = needInt(a[1], ("read_" + nm).c_str(), "offset", l, c);
				checkAccess(p, off, fixedSize(k), ("read_" + nm).c_str(), l, c);
				unsigned char buf[8];
				std::memcpy(buf, (const void *)(p + (uintptr_t)off), fixedSize(k));
				return loadFixed(k, buf);
			});
			define("write_" + nm, [k, nm](const std::vector<Value> &a, int l, int c) {
				if (a.size() != 3) throw ArgumentError("Ffi.write_" + nm + "(ptr, offset, value)", l, c);
				uintptr_t p = needPtr(a[0], ("write_" + nm).c_str(), l, c);
				long long off = needInt(a[1], ("write_" + nm).c_str(), "offset", l, c);
				checkAccess(p, off, fixedSize(k), ("write_" + nm).c_str(), l, c);
				const Value &v = deref(a[2]);
				unsigned char buf[8] = {0};
				if (k == FW_PTR) {
					if (v.type != ValueType::FIXED || fwKind(v) != FW_PTR) throw TypeError("Ffi.write_ptr() needs a ptr value, got " + std::string(what(v)), l, c);
					uint64_t u = (uint64_t)v.iVal;
					std::memcpy(buf, &u, 8);
				} else if (fwIsFloat(k)) {
					double d = v.type == ValueType::FLOAT || v.type == ValueType::FIXED ? (v.type == ValueType::FIXED && !fwIsFloat(fwKind(v)) ? (double)fixedInt(v) : v.fVal) : v.type == ValueType::INT ? (double)v.iVal : throw TypeError("Ffi.write_" + nm + "() needs a number, got " + what(v), l, c);
					if (k == FW_F32) { float f = (float)d; std::memcpy(buf, &f, 4); }
					else std::memcpy(buf, &d, 8);
				} else {
					y_i128 x;
					if (v.type == ValueType::INT) x = v.iVal;
					else if (v.type == ValueType::FIXED && !fwIsFloat(fwKind(v)) && fwKind(v) != FW_PTR) x = fixedInt(v);
					else throw TypeError("Ffi.write_" + nm + "() needs an integer, got " + what(v), l, c);
					if (!fwFits(k, x)) throw OverflowError("Ffi.write_" + nm + "(): " + fwI128ToString(x) + " does not fit " + fwRangeText(k), l, c);
					uint64_t u = (uint64_t)(long long)x;
					std::memcpy(buf, &u, fixedSize(k)); // little endian hosts only keep the low bytes first; big endian is not a supported target
				}
				std::memcpy((void *)(p + (uintptr_t)off), buf, fixedSize(k));
				return Value::None();
			});
		}
		define("read_bytes", [](const std::vector<Value> &a, int l, int c) {
			if (a.size() != 2) throw ArgumentError("Ffi.read_bytes(ptr, count)", l, c);
			uintptr_t p = needPtr(a[0], "read_bytes", l, c);
			long long n = needInt(a[1], "read_bytes", "count", l, c);
			if (n < 0) throw ValueError("Ffi.read_bytes(): count is negative", l, c);
			checkAccess(p, 0, (size_t)n, "read_bytes", l, c);
			return Value::Bytes(std::vector<uint8_t>((const uint8_t *)p, (const uint8_t *)p + n));
		});
		define("write_bytes", [](const std::vector<Value> &a, int l, int c) {
			if (a.size() != 3) throw ArgumentError("Ffi.write_bytes(ptr, offset, bytes)", l, c);
			uintptr_t p = needPtr(a[0], "write_bytes", l, c);
			long long off = needInt(a[1], "write_bytes", "offset", l, c);
			const Value &b = deref(a[2]);
			if (b.type != ValueType::BYTES) throw TypeError("Ffi.write_bytes() needs bytes, got " + std::string(what(b)), l, c);
			auto &d = static_cast<BytesObject *>(b.ref.get())->data;
			checkAccess(p, off, d.size(), "write_bytes", l, c);
			if (!d.empty()) std::memcpy((void *)(p + (uintptr_t)off), d.data(), d.size());
			return Value::None();
		});
		define("cstr", [](const std::vector<Value> &a, int l, int c) {
			if (a.size() != 1) throw ArgumentError("Ffi.cstr(ptr)", l, c);
			uintptr_t p = needPtr(a[0], "cstr", l, c);
			if (!p) throw NullReferenceError("Ffi.cstr(): the pointer is NULL", l, c);
			const char *s = (const char *)p;
			size_t n = std::strlen(s);
			std::vector<uint8_t> d((const uint8_t *)s, (const uint8_t *)s + n);
			long long bad = bytesBadUtf8(d);
			if (bad >= 0) throw ValueError("Ffi.cstr(): invalid UTF-8 at byte " + std::to_string(bad), l, c);
			return Value::String(std::string(s, n));
		});
		define("callback", [](const std::vector<Value> &a, int l, int c) -> Value {
#ifdef YLANG_HAVE_FFI
			if (a.size() != 2) throw ArgumentError("Ffi.callback(function, \"(ptr, int32) -> None\")", l, c);
			const Value &fn = deref(a[0]);
			if (!isFnValue(fn)) throw TypeError("Ffi.callback() needs a function, got " + std::string(what(fn)), l, c);
			if (deref(a[1]).type != ValueType::STRING) throw TypeError("Ffi.callback() needs the signature as a string: \"(ptr, int32) -> None\"", l, c);
			std::vector<ffi::Problem> pr;
			ffi::Type spec = ffi::parseTypeText("callback " + deref(a[1]).asString(), pr, false);
			if (!pr.empty()) fail("Ffi.callback(): " + pr[0].msg, l, c, pr[0].help);
			if (spec.k != ffi::K::Callback) fail("Ffi.callback(): the signature must look like \"(ptr, int32) -> None\"", l, c);
			for (auto &p : spec.cbParams)
				if (p.k != ffi::K::Fixed && p.k != ffi::K::Bool && p.k != ffi::K::Ptr && p.k != ffi::K::Str)
					fail("Ffi.callback(): a callback parameter of type " + p.text + " is not supported", l, c);
			spec.retained = true;
			auto cb = makeClosure(fn, spec, l, c);
			g_cbObjects[(uintptr_t)cb->code] = cb;
			auto obj = std::make_shared<InstanceObject>(cbClass());
			obj->fields["pointer"] = mkPtr(cb->code);
			Value v;
			v.type = ValueType::INSTANCE;
			v.ref = obj;
			return v;
#else
			fail("this ymm was built without FFI support", l, c);
#endif
		});
		define("read_struct", [](const std::vector<Value> &a, int l, int c) -> Value {
			if (a.size() != 3 || deref(a[0]).type != ValueType::STRING) throw ArgumentError("Ffi.read_struct(\"Vec2\", ptr, offset)", l, c);
			StructReg *r = findStruct(deref(a[0]).asString());
			if (!r) throw FFIError("Ffi.read_struct(): no `extern struct " + deref(a[0]).asString() + "` was declared", l, c);
			uintptr_t p = needPtr(a[1], "read_struct", l, c);
			long long off = needInt(a[2], "read_struct", "offset", l, c);
			checkAccess(p, off, r->info.size, "read_struct", l, c);
			return unpackStruct(*r, (const unsigned char *)(p + (uintptr_t)off), l, c);
		});
		define("write_struct", [](const std::vector<Value> &a, int l, int c) -> Value {
			if (a.size() != 3) throw ArgumentError("Ffi.write_struct(ptr, offset, value)", l, c);
			uintptr_t p = needPtr(a[0], "write_struct", l, c);
			long long off = needInt(a[1], "write_struct", "offset", l, c);
			const Value &v = deref(a[2]);
			if (v.type != ValueType::INSTANCE) throw TypeError("Ffi.write_struct() needs an extern struct value, got " + std::string(what(v)), l, c);
			StructReg *r = findStruct(static_cast<InstanceObject *>(v.ref.get())->klass->name);
			if (!r) throw TypeError("Ffi.write_struct() needs an extern struct value, got an instance of " + static_cast<InstanceObject *>(v.ref.get())->klass->name, l, c);
			checkAccess(p, off, r->info.size, "write_struct", l, c);
			std::vector<unsigned char> buf(r->info.size + 16, 0);
			packStruct(*r, v, buf.data(), "Ffi.write_struct()", l, c);
			std::memcpy((void *)(p + (uintptr_t)off), buf.data(), r->info.size);
			return Value::None();
		});
		define("errno", [](const std::vector<Value> &a, int l, int c) {
			if (!a.empty()) throw ArgumentError("Ffi.errno()", l, c);
			return Value::Fixed(FW_I32, g_errno);
		});
		define("strerror", [](const std::vector<Value> &a, int l, int c) {
			if (a.size() != 1) throw ArgumentError("Ffi.strerror(code)", l, c);
			int code = (int)needInt(a[0], "strerror", "code", l, c);
#ifdef _WIN32
			char *buf = nullptr;
			DWORD n = FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, (DWORD)code, 0, (LPSTR)&buf, 0, nullptr);
			std::string s = n && buf ? std::string(buf, n) : std::string("error ") + std::to_string(code);
			if (buf) LocalFree(buf);
			while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
			return Value::String(s);
#else
			return Value::String(std::strerror(code));
#endif
		});
		Value modVal;
		modVal.type = ValueType::CLASS;
		modVal.ref = ns;
		if (symbols.empty())
			env->set("Ffi", modVal, true, true);
	};
}
