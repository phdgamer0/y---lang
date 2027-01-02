// Out-of-line half of include/ylang/strict_rt.hpp: the slow paths of the native backend for strict files. Everything here
// goes through the VM's own library (values, operators, built-in functions and methods, error types, number formatting),
// so a native program prints what the VM prints. Generated code never sees a VM type.
#if defined(__APPLE__)
// macOS hides getcontext/makecontext/swapcontext unless _XOPEN_SOURCE is set; _DARWIN_C_SOURCE keeps MAP_ANON etc. visible
#define _XOPEN_SOURCE 600
#define _DARWIN_C_SOURCE
#endif
#include <atomic>
#include <mutex>
#include <unistd.h>
#include "ylang/strict_rt.hpp"
#include "ylang/diagnostics.hpp"
#include "ylang/errors.hpp"
#include "ylang/objects.hpp"
#include "ylang/vm.hpp"
#include "ylang/conc.hpp"
#include "ylang/fixed.hpp"
#include "methods_ext.hpp"
#include "ylang/strict_types.hpp"
#include "ylang/conv_parse.hpp"
#include <cerrno>
#include <map>
#include <set>
#include <unordered_map>
#include <algorithm>
#include <iostream>
#if !defined(_WIN32)
#include <pthread.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <ucontext.h>
#endif

// the marker the program side of include/ylang/strict_rt.hpp refers to: present only when this library uses the same reference-count policy
extern "C" const int YS_RC_MARKER = 0;

namespace ys {
long max_depth = [] {
	if (const char *e = std::getenv("YMM_TEST_DEPTH")) return std::max(2L, std::atol(e)); // see yrun.cpp
	const char *e = std::getenv("YMM_MAX_DEPTH"); long n = e ? std::atol(e) : 0; return n >= 100 && n <= 5000000 ? n : 20000L; }(); // the VM accepts 100 .. 5,000,000 and keeps 20,000 for anything else
static std::string gScript = "program.ymm";

// ------------------------------------------------------------------------------------------------ errors
struct Err {
	LangError e;
};
static const char *const *gFiles = nullptr; // the names of the program and the files it imports, by number
void set_files(const char *const *names) { gFiles = names; }
int shown_line(int line) { return gFiles ? line % 1000000 : line; }
// the code of an imported file has that file in its line numbers: 1,000,000 * its number + the line
static LangError &place(LangError &e) {
	if (gFiles && e.line >= 1000000) {
		if (e.file.empty()) e.file = gFiles[e.line / 1000000];
		e.line %= 1000000;
	}
	return e;
}
static Error wrap(LangError e) {
	Error r;
	r.p = mksp<LangError>(std::move(place(e)));
	return r;
}
static void show_warning(const LangError &e) {
	std::cout.flush();
	renderDiagnostic(std::cerr, toDiagnostic(e, true), "", e.file.empty() ? gScript : e.file);
}
// a copy that shares no count with `e` (a failed task's error is delivered to every joiner on its own worker: the payload count is not atomic); an error that carries an object is shared as it is
Error clone_error(const Error &e) {
	if (e.obj) return e;
	Error r;
	r.p = mksp<LangError>(*static_cast<const LangError *>(e.p.get()));
	return r;
}
static const LangError &le(const Error &e) { return *static_cast<const LangError *>(e.p.get()); }
bool Error::is(const char *type) const {
	if (type[0] == 'E' && !std::strcmp(type, "Error") && (le(*this).type == "CancelledError" || le(*this).type == "DeadlineError")) return false; // CancelledError is not an Error (errorTypeMatches): only `catch CancelledError` takes it
	for (const auto &n : le(*this).lineage)
		if (n == type) return true;
	std::string t = le(*this).type;
	while (!t.empty()) {
		if (t == type) return true;
		const ErrorTypeInfo *info = findErrorType(t);
		if (!info) return false;
		t = info->parent;
	}
	return false;
}
std::string Error::message() const { return obj ? static_cast<ErrObj *>(obj.get())->message : le(*this).message; }
std::string Error::type() const { return le(*this).type; }
std::string Error::str() const { return obj ? obj->ys_str() : le(*this).message.empty() ? le(*this).type : le(*this).type + ": " + le(*this).message; } // an empty message prints the type alone (S15)
int64_t Error::code() const { return obj ? static_cast<ErrObj *>(obj.get())->code : le(*this).code; }
int Error::line() const { return obj ? (int)static_cast<ErrObj *>(obj.get())->line : le(*this).line; }
int Error::col() const { return obj ? (int)static_cast<ErrObj *>(obj.get())->col : le(*this).col; }
int64_t err_code(const char *type) {
	const ErrorTypeInfo *i = findErrorType(type);
	return i ? i->code : -1000000;
}
// ruling 2: an error that no active try takes is uncaught: the VM does not unwind the frames then, it destroys the survivors newest first (run_exit_destructors)
static void sweep_if_uncaught(const Error &e);
[[noreturn]] static void ythrow(const Error &e) { sweep_if_uncaught(e); throw e; }
// the VM's throwErrorValue for an instance: a position already stored in the object (line, col > 0) is kept (a rethrow)
static Error obj_error(const op<ErrObj> &o, int line, int col) {
	std::vector<std::string> lin = o->ys_lineage();
	LangError e(lin.empty() ? "Error" : lin[0], o->message, o->code, line, col);
	e.lineage = std::move(lin);
	place(e);
	if (o->line <= 0) o->line = e.line;
	if (o->col <= 0) o->col = e.col;
	e.line = (int)o->line;
	e.col = (int)o->col;
	Error r;
	r.p = mksp<LangError>(std::move(e));
	r.obj = o;
	return r;
}
Error obj_to_throw(const op<ErrObj> &o, int line, int col) {
	if (!o) raise("TypeError", "only errors can be thrown, got None", line, col);
	Error r = obj_error(o, line, col);
	sweep_if_uncaught(r);
	return r;
}
[[noreturn]] void throw_obj(const op<ErrObj> &o, int line, int col) { throw obj_to_throw(o, line, col); }
void warn_obj(const op<ErrObj> &o, int line, int col) {
	if (!o) raise("TypeError", "only errors can be thrown, got None", line, col);
	Error r = obj_error(o, line, col);
	for (auto *regs : try_regs)
		for (const char *n : *regs)
			if (r.is(n)) throw r;
	show_warning(le(r));
}
[[noreturn]] void raise(const char *type, const std::string &msg, int line, int col) {
	ythrow(wrap(makeError(type, msg, line, col)));
}
[[noreturn]] void rethrow(const Error &e) { ythrow(e); }
[[noreturn]] void raise_aggregate(const std::vector<Error> &errs) {
	std::string msg = std::to_string(errs.size()) + " tasks failed:";
	for (auto &x : errs) msg += " [" + x.type() + ": " + x.message() + "]";
	LangError e = makeError("AggregateError", msg, 0, 0);
	Error r = wrap(e);
	r.kids = std::make_shared<const std::vector<Error>>(errs);
	ythrow(r);
}
[[noreturn]] void import_syntax_error(const char *file, const char *source, int line, int col) {
	registerModuleSource(file, source);
	try { vmParseModuleOrThrow(file, source); } catch (LangError &e) { if (e.file.empty()) e.file = file; ythrow(wrap(e)); }
	raise("InternalError", std::string("the module ") + file + " parses", line, col);
}
[[noreturn]] void throw_val(const Error &e, int line, int col) {
	LangError &m = const_cast<LangError &>(le(e));
	if (m.line == 0) { m.line = line; m.col = col; place(m); }
	ythrow(e);
}
Error make_error(const char *type, const std::string &msg, bool has_code, int64_t code, int line, int col) {
	LangError e = makeError(type, msg, line, col);
	if (has_code) e.code = code;
	return wrap(e);
}
thread_local std::vector<const std::vector<const char *> *> try_regs;
void warn_or_raise(const char *type, const std::string &msg, int line, int col) {
	Error w = wrap(makeError(type, msg, line, col));
	for (auto *regs : try_regs)
		for (const char *n : *regs)
			if (w.is(n)) throw w;
	show_warning(le(w));
}
void warn_plain(const char *type, const std::string &msg, int line, int col) {
	// ruling 13: the diagnostic renderer, like every other run-time warning
	LangError e = makeError(type, msg, line, col);
	show_warning(place(e));
}
[[noreturn]] void raise_none_get(const char *name, int line, int col) { raise("AttributeError", std::string("Cannot read property '") + name + "' of None", line, col); }
[[noreturn]] void raise_none_call(const char *name, int line, int col) { raise("AttributeError", std::string("None() has no method '") + name + "'", line, col); }
[[noreturn]] void raise_none_set(int line, int col) { raise("AttributeError", "Cannot set property on non-object", line, col); }
[[noreturn]] void raise_int_ovf(const char *op, i64 a, i64 b, int line, int col) {
	std::string d = fwOverflowDetail("int", 64, true, op, std::to_string(a), std::to_string(b));
	raise("OverflowError", "Integer overflow: " + d + " (--int-overflow=raise)", line, col);
}
[[noreturn]] void raise_recursion(int file) {
	raise("RecursionError", "Maximum recursion depth exceeded (" + std::to_string(max_depth) + " nested calls). Check the base case of the recursive function.", file);
}
void at_thread_end(void (*f)()) {
	struct Ends {
		std::vector<void (*)()> fs;
		~Ends() { for (auto g : fs) g(); }
	};
	static thread_local Ends ends;
	ends.fs.push_back(f);
}
[[noreturn]] void frame_raise(int file) {
	++frames_left; // a constructor that raises has no destructor
	raise_recursion(file);
}
#ifdef __MINGW32__
void frame_slow(int file) { if (stack_low()) frame_raise(file); }
bool room_slow(size_t bytes) { return !stack_low(bytes); }
#endif
[[noreturn]] void raise_key(const std::string &key, bool del, int line, int col) {
	raise("KeyError", del ? "Cannot delete key " + key + ": it is not in the dictionary" : "Key not found: " + key, line, col);
}
[[noreturn]] void raise_tuple_big_(const std::string &pre, const std::string &expected, const std::vector<std::string> &names, const std::vector<I> &vals, int line, int col) {
	std::string got = "tuple()[";
	for (size_t i = 0; i < names.size(); i++) {
		got += (i ? ", " : "") + (vals[i].b ? std::string("bigint()") : names[i]);
		if (vals[i].b) big_free(vals[i].b);
	}
	if (pre == "Cannot put ") raise("TypeError", pre + got + "] into " + expected, line, col); // stored in a collection
	raise("TypeError", pre + "expected " + expected + ", got " + got + "]", line, col);
}
[[noreturn]] void lit_big(const I *v, const unsigned *len, size_t rows, const char *pre, const char *into, int line, int col) { // rows 0: one list of len[0] ints, else a list of `rows` lists
	auto word = [&](unsigned n) { // the types of the elements in order of first appearance
		std::string t;
		bool big = false, small = false;
		for (; n; n--, v++) {
			bool &seen = v->b ? big : small;
			if (!seen) t += (t.empty() ? "" : ", ") + std::string(v->b ? "bigint()" : "int()");
			seen = true;
			I x = *v;
			drop(x);
		}
		return "list()[" + t + "]";
	};
	std::string got;
	if (!rows) got = word(len[0]);
	else {
		std::vector<std::string> seen;
		for (size_t r = 0; r < rows; r++) if (std::string w = word(len[r]); std::find(seen.begin(), seen.end(), w) == seen.end()) { got += (got.empty() ? "" : ", ") + w; seen.push_back(w); }
		got = "list()[" + got + "]";
	}
	if (*into) raise("TypeError", pre + got + " into " + into, line, col);
	raise("TypeError", std::string(pre) + "expected " + (rows ? "list()[list()[int()]]" : "list()[int()]") + ", got " + got, line, col);
}
[[noreturn]] void raise_set_missing(const std::string &key, int line, int col) { raise("KeyError", "Element not found in set: " + key, line, col); }
[[noreturn]] void raise_index(int line, int col) { raise("IndexError", "List index out of range", line, col); }
[[noreturn]] void raise_zero_div(int line, int col) { raise("DivisionByZeroError", "Division by zero", line, col); }
[[noreturn]] void raise_zero_mod(int line, int col) { raise("DivisionByZeroError", "Modulo by zero", line, col); }
const std::string *const letters = [] {
	auto *t = new std::string[256];
	for (int c = 0; c < 256; c++) t[c].assign(1, (char)c);
	return t;
}();
[[noreturn]] void raise_str_index(const char *msg, int line, int col) { raise("IndexError", msg, line, col); }
size_t room_wanted(size_t size, double more, size_t bytes) {
	const size_t most = ((size_t)1 << 26) / bytes;
	const double room = more * 1.0625 + 4;
	const size_t add = room < (double)most ? (size_t)room : most;
	return size + (add > size ? add : size);
}
[[noreturn]] void raise_assert(const std::string &msg, bool hasMsg, int line, int col) {
	raise("AssertionError", hasMsg ? msg : "Assertion failed on line " + std::to_string(shown_line(line)), line, col);
}
[[noreturn]] void raise_big(Big *box, int sink, const char *name, int line, int col) {
	if (box) big_free(box);
	if (sink == S_DEOPT) throw Deopt{};
	std::string n = name ? name : "";
	switch (sink) {
	case S_LOCKED: raise("TypeError", "Cannot change type of locked variable (an int() stays an int(); no growing into a BigInt)", line, col);
	case S_LOCKREF: raise("TypeError", "Cannot change type of locked variable via reference: it holds int(), got bigint()", line, col);
	case S_TYPED:
	case S_PARAM: raise("TypeError", "Type mismatch for '" + n + "': expected int(), got bigint()", line, col);
	case S_RETURN: raise("TypeError", "Return type mismatch in '" + n + "': expected int(), got bigint()", line, col);
	case S_FIELD: raise("TypeError", "Cannot change type of locked field '" + n + "': it holds int(), got bigint()", line, col);
	case S_OTYPED:
	case S_OPARAM: raise("TypeError", "Type mismatch for '" + n + "': expected int()|None(), got bigint()", line, col);
	case S_ORETURN: raise("TypeError", "Type mismatch for the return value of '" + n + "': expected int()|None(), got bigint()", line, col);
	case S_OFIELD: raise("TypeError", "Type mismatch for field '" + n + "': expected int()|None(), got bigint()", line, col);
	case S_ELEM: raise("TypeError", "Cannot put bigint() into list()[int()]", line, col);
	case S_DVALS: raise("TypeError", "Cannot put bigint() into dict()[string(), int()] as a value", line, col);
	case S_DVALI: raise("TypeError", "Cannot put bigint() into dict()[int(), int()] as a value", line, col);
	case S_INDEX: raise("IndexError", "List index out of range", line, col);
	case S_COMP: throw CompOvf{};
	case S_SKIP: raise("ValueError", "skip amount is too large (it must fit a 64-bit int)", line, col);
	default: raise("OverflowError", "range bound is too large (limit 2**53)", line, col);
	}
}

// an error that a callback of this program raises, on its way through a library (which catches it as the VM's error: an Http server answers 500) or through the VM's own code
struct CarriedError : LangError {
	Error native;
	CarriedError(const LangError &e, const Error &n) : LangError(e), native(n) { message = n.message(); }
};
static thread_local int in_library = 0; // a call into a library is running: what its callbacks raise may be caught there
struct InLibrary {
	InLibrary() { in_library++; }
	~InLibrary() { in_library--; }
};
// translate whatever the VM library threw into a ys::Error
[[noreturn]] static void convertCurrent(int line, int col) {
	try {
		throw;
	} catch (const CarriedError &e) {
		ythrow(e.native);
	} catch (const LangError &e) {
		LangError c = e;
		if (c.line == 0 && line) { c.line = line; c.col = col; }
		ythrow(wrap(c));
	} catch (const std::runtime_error &e) {
		try {
			throwOpError(e, line, col);
		} catch (const LangError &le2) {
			ythrow(wrap(le2));
		}
		ythrow(wrap(ValueError(e.what(), line, col)));
	} catch (const std::exception &e) {
		std::string m = e.what();
		if (m.find("zero") != std::string::npos) ythrow(wrap(DivisionByZeroError(m, line, col)));
		ythrow(wrap(ValueError(m, line, col)));
	}
}
#define GUARD(line, col, ...) try { __VA_ARGS__ } catch (const Error &) { throw; } catch (...) { convertCurrent(line, col); }

// ------------------------------------------------------------------------------------------------ the VM behind the bridge
struct Boot {
	Interpreter interp;
	std::shared_ptr<VM> vm = std::make_shared<VM>();
	Boot() {
		vm->globals = interp.env;
		vm->methodResolver = [this](MethodCallExpr *m) { return interp.Resolve_methods(m); };
		vm->importResolver = [this](std::string l, std::vector<std::string> s, std::shared_ptr<Env> te) { interp.resolveImport(l, s, te); };
	}
};
static Boot &boot() {
	static Boot *b = new Boot();
	return *b;
}

namespace bridge {
bool g_on = false;
static std::mutex g_mu;
static YS_TLS int g_depth = 0; // the nesting of this thread's guards (tasks of one worker share it: a task never switches while it holds the lock, Release sees to that)
void gc_off() { g_vmGcOff = true; } // D210: a native program that reaches the VM bridge never runs the VM's cycle collector
void enable() { g_vmMt = true; g_vmGcOff = true; g_on = true; }
bool lock_slow() { if (g_depth++ == 0) g_mu.lock(); return true; }
void unlock_slow() { if (--g_depth == 0) g_mu.unlock(); }
int Release::unlock_all() { int d = g_depth; if (d) { g_depth = 0; g_mu.unlock(); } return d; }
void Release::relock(int d) { g_mu.lock(); g_depth = d; }
} // namespace bridge
// A big integer of a native program: the number itself while it fits 128 bits (one block, no VM object), beyond that the VM's value. The rest of the runtime only knows ys::Big.
#ifdef __SIZEOF_INT128__
typedef __int128 Wide;
typedef unsigned __int128 UWide;
#define YS_WIDE 1
#endif
struct Box {
	bool vm;
	union {
		uint64_t part[2]; // low, high
		Value v;
	};
	explicit Box(const Value &x) : vm(true), v(x) {}
	~Box() { if (vm) v.~Value(); }
	Box(const Box &) = delete;
	Box &operator=(const Box &) = delete;
#ifdef YS_WIDE
	explicit Box(Wide n) : vm(false) { set(n); }
	void set(Wide n) { part[0] = (uint64_t)n; part[1] = (uint64_t)((UWide)n >> 64); }
	Wide num() const { return (Wide)(((UWide)part[1] << 64) | part[0]); }
#endif
};
// the VM's arithmetic behind the slow path (a BigInt appears only when an int expression overflows). A bigint is a private value (the collector list and the guards are per thread, EvaluateConstBinary on integers reads no shared state), so it takes no lock
static Box &box(Big *b) { return *reinterpret_cast<Box *>(b); }
void big_free(Big *b) { if ((uintptr_t)b > 1) delete reinterpret_cast<Box *>(b); } // (1 is a small bigint without a box: see I)
#ifdef YS_WIDE
static inline Big *mkwide(Wide n) { return reinterpret_cast<Big *>(new Box(n)); }
Big *mkbig(const Value &v) {
	const auto &o = *static_cast<BigIntObject *>(v.ref.get());
	UWide m = 0;
	for (size_t i = o.chunks.size(); i-- > 0 && o.chunks.size() <= 4;) m = (m << 32) | o.chunks[i];
	if (o.chunks.size() > 4 || m >> 127) return reinterpret_cast<Big *>(new Box(v));
	return mkwide(o.isNegative ? -(Wide)m : (Wide)m);
}
static Value toValue(I x) {
	if (!x.b) return Value::Int(x.v);
	if (!big_boxed(x)) return Value::BigInt((int64_t)x.v);
	const Box &b = box(x.b);
	if (b.vm) return b.v;
	const Wide n = b.num();
	UWide m = n < 0 ? 0 - (UWide)n : (UWide)n;
	std::vector<uint32_t> c;
	do c.push_back((uint32_t)m); while (m >>= 32);
	return Value::BigInt(std::make_shared<BigIntObject>(std::move(c), n < 0));
}
static inline bool wide(I x, Wide &n) { // x as a 128-bit number
	if (!big_boxed(x)) { n = x.v; return true; }
	if (box(x.b).vm) return false;
	n = box(x.b).num();
	return true;
}
// a result: a plain int when it fits 64 bits (as Value::BigInt of a result does), else a bigint in the block of an operand or a new one; the operands (128-bit ones) are used up
static inline bool fits64(Wide n) { return n == (Wide)(i64)n; }
static inline I put(Wide n, I a, I b = I{0, nullptr}) {
	if (!big_boxed(a)) std::swap(a, b);
	if (b.b) big_free(b.b);
	if (fits64(n)) {
		if (a.b) big_free(a.b);
		return I{(i64)n, nullptr};
	}
	if (!big_boxed(a)) return I{0, mkwide(n)};
	box(a.b).set(n);
	return I{0, a.b};
}
// a op b in 128 bits; false: the VM's arithmetic has to do it (an error too)
static bool wide_bin(int op, I a, I b, I &out) {
	Wide x, y, r;
	if (!wide(a, x) || !wide(b, y)) return false;
	switch (op) {
	case ADD: if (__builtin_add_overflow(x, y, &r)) return false; break;
	case SUB: if (__builtin_sub_overflow(x, y, &r)) return false; break;
	case MUL: if (__builtin_mul_overflow(x, y, &r)) return false; break;
	case FDIV: case MOD: {
		if (y == 0 || y == -1) return false;
		const Wide q = x / y, m = x - q * y;
		const bool down = m != 0 && (m < 0) != (y < 0); // both round down
		r = op == FDIV ? q - down : down ? m + y : m;
		break;
	}
	case BAND: r = x & y; break;
	case BOR: r = x | y; break;
	case BXOR: r = x ^ y; break;
	case SHR:
		if (b.b || y < 0) return false;
		r = x >> (y > 127 ? 127 : (int)y);
		break;
	case SHL:
		if (b.b || y < 0 || y > 126) return false;
		r = (Wide)((UWide)x << (int)y);
		if ((r >> (int)y) != x) return false;
		break;
	default: return false;
	}
	out = put(r, a, b);
	return true;
}
static std::string wide_str(Wide n) {
	UWide m = n < 0 ? 0 - (UWide)n : (UWide)n;
	char buf[48], *const end = buf + sizeof buf, *p = end;
	const uint64_t chunk = 10000000000000000000ull; // 10^19
	while (m >= chunk) {
		uint64_t low = (uint64_t)(m % chunk);
		m /= chunk;
		for (int i = 0; i < 19; i++, low /= 10) *--p = (char)('0' + low % 10);
	}
	uint64_t top = (uint64_t)m;
	do *--p = (char)('0' + top % 10); while (top /= 10);
	if (n < 0) *--p = '-';
	return std::string(p, end);
}
#else
Big *mkbig(const Value &v) { return reinterpret_cast<Big *>(new Box(v)); }
static Value toValue(I x) { return !x.b ? Value::Int(x.v) : big_boxed(x) ? box(x.b).v : Value::BigInt((int64_t)x.v); }
#endif
static I fromValue(const Value &v0) {
	Value v = v0;
	if (v.type == ValueType::REFERENCE && v.get_ptr_safe()) v = *v.get_ptr_safe();
	if (v.type == ValueType::INT) return I{v.iVal, nullptr};
	if (v.type == ValueType::BOOL) return I{v.bVal ? 1 : 0, nullptr};
	if (v.type == ValueType::FIXED) return I{v.iVal, nullptr}; // an int64 place: a plain int64_t in C++ (the other fixed-width types have their own read_back)
	if (v.type == ValueType::BIGINT) return I{0, mkbig(v)}; // a BigInt value stays boxed, even one that fits 64 bits (S9: a small BigInt differs from an int under `===` and as an index)
	if (v.type == ValueType::FLOAT) { // the VM turned a float into an int-valued result (`//`): not reached for int-typed nodes
		if (v.fVal != std::trunc(v.fVal)) raise("TypeError", "internal: the float " + valueToString(v) + " came back where an int was expected"); // `2.pow(-1)` is 0.5: never cut it to 0
		if (!(v.fVal >= -9223372036854775808.0 && v.fVal < 9223372036854775808.0)) raise("TypeError", "internal: a float outside the int64 range came back where an int was expected"); // a C++ cast of it is undefined
		return I{(int64_t)v.fVal, nullptr};
	}
	raise("TypeError", "internal: expected an integer from the library, got " + typeSpecName(v.type));
}
static TokenType opToken(int op) {
	switch (op) {
	case ADD: return TokenType::PLUS;
	case SUB: return TokenType::MINUS;
	case MUL: return TokenType::STAR;
	case FDIV: return TokenType::FLOOR_DIV;
	case MOD: return TokenType::MOD;
	case SHL: return TokenType::BITWISE_SHL;
	case SHR: return TokenType::BITWISE_SHR;
	case POW: return TokenType::POW;
	case BAND: return TokenType::BITWISE_AND;
	case BOR: return TokenType::BITWISE_OR;
	case DIV: return TokenType::SLASH;
	default: return TokenType::BITWISE_XOR;
	}
}
static Value valBin(TokenType t, const Value &a, const Value &b, int line, int col) {
	GUARD(line, col, return EvaluateConstBinary(t, a, b););
	return Value::None();
}
I slow_bin(int op, I a, I b, int line, int col) {
#ifdef YS_WIDE
	if (I r; wide_bin(op, a, b, r)) return r;
#endif
	Value x = toValue(a), y = toValue(b);
	if (a.b) big_free(a.b);
	if (b.b) big_free(b.b);
	return fromValue(valBin(opToken(op), x, y, line, col));
}
I slow_neg(I a) {
#ifdef YS_WIDE
	if (I r; wide_bin(SUB, I{0, nullptr}, a, r)) return r;
#endif
	Value x = toValue(a);
	if (a.b) big_free(a.b);
	return fromValue(valBin(TokenType::MINUS, Value::Int(0), x, 0, 0));
}
I slow_abs(I a) {
#ifdef YS_WIDE
	if (Wide n; a.b && wide(a, n)) return n < 0 ? slow_neg(a) : a;
#endif
	Value x = toValue(a);
	if (a.b) big_free(a.b);
	bool neg = valBin(TokenType::LT, x, Value::Int(0), 0, 0).isTruthy();
	return neg ? fromValue(valBin(TokenType::MINUS, Value::Int(0), x, 0, 0)) : fromValue(x);
}
I slow_bnot(I a) {
#ifdef YS_WIDE
	if (Wide n; a.b && wide(a, n)) return put(-1 - n, a);
#endif
	Value x = toValue(a);
	if (a.b) big_free(a.b);
	return fromValue(valBin(TokenType::MINUS, valBin(TokenType::MINUS, Value::Int(0), x, 0, 0), Value::Int(1), 0, 0)); // ~x == -x - 1
}
bool slow_cmp(int op, I a, I b) {
#ifdef YS_WIDE
	if (Wide m, n; wide(a, m) && wide(b, n)) {
		if (a.b) big_free(a.b);
		if (b.b) big_free(b.b);
		switch (op) {
		case 0: return m < n;
		case 1: return m <= n;
		case 2: return m > n;
		case 3: return m >= n;
		case 4: return m == n;
		default: return m != n;
		}
	}
#endif
	Value x = toValue(a), y = toValue(b);
	if (a.b) big_free(a.b);
	if (b.b) big_free(b.b);
	static const TokenType t[6] = {TokenType::LT, TokenType::LTE, TokenType::GT, TokenType::GTE, TokenType::STRICT_EQ, TokenType::STRICT_NEQ};
	return valBin(t[op], x, y, 0, 0).isTruthy();
}
double slow_tof(I a) {
#ifdef YS_WIDE
	if (Wide n; a.b && wide(a, n)) { big_free(a.b); return (double)n; }
#endif
	Value x = toValue(a);
	if (a.b) big_free(a.b);
	return x.asFloat();
}
std::string slow_str(I a) {
#ifdef YS_WIDE
	if (Wide n; a.b && wide(a, n)) { big_free(a.b); return wide_str(n); }
#endif
	std::string s = valueToString(toValue(a));
	if (a.b) big_free(a.b);
	return s;
}
I big_lit(const char *dec) { return fromValue(Value::BigInt(std::string(dec))); }
bool big_small(I x, i64 &out) {
#ifdef YS_WIDE
	if (Wide n; wide(x, n)) { out = (i64)n; big_free(x.b); return fits64(n); }
#endif
	long long o = 0; // the VM's int64 is `long long`: the border
	bool fits = static_cast<BigIntObject *>(toValue(x).ref.get())->fitsInt64(o);
	out = o;
	big_free(x.b);
	return fits;
}
#ifdef YS_WIDE
I to_bg(I x) { return x.b ? x : I{x.v, small_big}; }
I slow_clone(I a) { if (!big_boxed(a)) return a; return I{a.v, box(a.b).vm ? mkbig(box(a.b).v) : mkwide(box(a.b).num())}; }
#else
I to_bg(I x) { return x.b ? x : I{x.v, small_big}; }
I slow_clone(I a) { if (!big_boxed(a)) return a; return I{a.v, mkbig(box(a.b).v)}; }
#endif
bool slow_truthy(I a) {
	bool t = toValue(a).isTruthy();
	if (a.b) big_free(a.b);
	return t;
}
I ipow(I a, i64 e, int line, int col) {
	if (a.b == nullptr) {
		// fast loop with overflow detection
		i64 r = 1, base = a.v;
		i64 n = e;
		bool ovf = false;
		while (n > 0 && !ovf) {
			if (n & 1) ovf |= __builtin_mul_overflow(r, base, &r);
			n >>= 1;
			if (n > 0) ovf |= __builtin_mul_overflow(base, base, &base);
		}
		if (!ovf) return I{r, nullptr};
	}
#ifdef YS_WIDE
	if (Wide base; e >= 0 && wide(a, base)) {
		Wide r = 1;
		bool ovf = false;
		for (i64 n = e; n > 0 && !ovf;) {
			if (n & 1) ovf |= __builtin_mul_overflow(r, base, &r);
			n >>= 1;
			if (n > 0) ovf |= __builtin_mul_overflow(base, base, &base);
		}
		if (!ovf) return put(r, a);
	}
#endif
	return slow_bin(POW, a, I{e, nullptr}, line, col);
}
bool cmp_if_slow(int op, I a, double b) {
	Value x = toValue(a), y = Value::Float(b);
	if (a.b) big_free(a.b);
	static const TokenType t[6] = {TokenType::LT, TokenType::LTE, TokenType::GT, TokenType::GTE, TokenType::EQ, TokenType::NEQ};
	if (op >= 4) { // ==, != never reach here (the emitter compares truthiness)
		return false;
	}
	return valBin(t[op], x, y, 0, 0).isTruthy();
}
double divi_slow(I a, I b, int line, int col) {
	Value x = toValue(a), y = toValue(b);
	if (a.b) big_free(a.b);
	if (b.b) big_free(b.b);
	return valBin(TokenType::SLASH, x, y, line, col).asFloat();
}
I ffloor(double a, double b, int line, int col) {
	return fromValue(valBin(TokenType::FLOOR_DIV, Value::Float(a), Value::Float(b), line, col));
}
I from_double(double d, int line, int col) {
	GUARD(line, col, {
		YS_BRIDGE; // the environment is shared by the workers
		Value r = boot().interp.env->get("int");
		auto *nf = static_cast<NativeFunctionObject *>(r.ref.get());
		return fromValue(nf->func({Value::Float(d)}, line, col));
	});
	return I{0, nullptr};
}
I int_of(I x, int line, int col) { // int(x) of a bigint: the VM's own int(): an int when it fits 64 bits, else OverflowError
	if (!x.b) return x;
#ifdef YS_WIDE
	if (Wide n; wide(x, n) && fits64(n)) { big_free(x.b); return I{(i64)n, nullptr}; }
#endif
	Value v = toValue(x);
	big_free(x.b);
	GUARD(line, col, {
		YS_BRIDGE; // the environment is shared by the workers
		Value r = boot().interp.env->get("int");
		return fromValue(static_cast<NativeFunctionObject *>(r.ref.get())->func({v}, line, col));
	});
	return I{0, nullptr};
}
double powf_(double a, double b, int line, int col) { // not in the header: a compiler that sees the exponent turns pow(x, 2.0) into x * x, which rounds differently now and then
	if (a == 0.0 && b < 0) return valBin(TokenType::POW, Value::Float(a), Value::Float(b), line, col).asFloat(); // raises
	return std::pow(a, b);
}
double mix_slow(int op, I a, double b, bool flip, int line, int col) {
	Value x = toValue(a), y = Value::Float(b);
	if (a.b) big_free(a.b);
	return (flip ? valBin(opToken(op), y, x, line, col) : valBin(opToken(op), x, y, line, col)).asFloat();
}
I mix_floordiv_slow(I a, double b, bool flip, int line, int col) {
	Value x = toValue(a), y = Value::Float(b);
	if (a.b) big_free(a.b);
	return fromValue(flip ? valBin(TokenType::FLOOR_DIV, y, x, line, col) : valBin(TokenType::FLOOR_DIV, x, y, line, col));
}
double pow_if(I a, double b, int line, int col) {
	if (!a.b) return powf_((double)a.v, b, line, col);
	Value x = toValue(a);
	if (a.b) big_free(a.b);
	return valBin(TokenType::POW, x, Value::Float(b), line, col).asFloat();
}

// ------------------------------------------------------------------------------------------------ output
void out(const std::string &s) { fwrite(s.data(), 1, s.size(), stdout); }
void out(const char *s, size_t n) { fwrite(s, 1, n, stdout); }
void eout(const char *s, size_t n) { fflush(stdout); fwrite(s, 1, n, stderr); fflush(stderr); }
void eout(const std::string &s) { eout(s.data(), s.size()); }
void flush() { fflush(stdout); }
std::string fmt_f(double d) { return valueToString(Value::Float(d)); }
std::string fmt_i(I x) { return x.b ? slow_str(x) : std::to_string(x.v); }
// ---- texts made of pieces (ys::Tx)
static inline unsigned digits10(uint64_t u) {
	unsigned n = 1;
	for (;; u /= 10000, n += 4) {
		if (u < 10) return n;
		if (u < 100) return n + 1;
		if (u < 1000) return n + 2;
		if (u < 10000) return n + 3;
	}
}
static inline uint64_t mag(i64 v) { return v < 0 ? 0ull - (uint64_t)v : (uint64_t)v; }
static inline size_t tx_body(const Tx &t) { return t.p ? t.n : digits10(mag(t.v)) + (t.v < 0); }
static inline size_t tx_len(std::initializer_list<Tx> l) {
	size_t n = 0;
	for (const Tx &t : l) { const size_t k = tx_body(t); n += k < t.w ? t.w : k; }
	return n;
}
static inline char *tx_copy(char *o, const char *p, size_t n) { // (most pieces are a few bytes: no call for them)
	if (n > 16) { memcpy(o, p, n); return o + n; }
	if (n >= 8) { uint64_t x, y; memcpy(&x, p, 8); memcpy(&y, p + n - 8, 8); memcpy(o, &x, 8); memcpy(o + n - 8, &y, 8); return o + n; }
	if (n >= 4) { uint32_t x, y; memcpy(&x, p, 4); memcpy(&y, p + n - 4, 4); memcpy(o, &x, 4); memcpy(o + n - 4, &y, 4); return o + n; }
	for (size_t i = 0; i < n; i++) o[i] = p[i];
	return o + n;
}
static inline char *tx_num(char *o, i64 v, size_t n) { // n: how many characters v has
	uint64_t u = mag(v);
	char *e = o + n;
	if (v < 0) *o = '-';
	for (char *q = e; ; ) {
		if (u < 10) { *--q = (char)('0' + u); break; }
		const unsigned r = (unsigned)(u % 100);
		u /= 100;
		*--q = (char)('0' + r % 10);
		*--q = (char)('0' + r / 10);
		if (!u) break;
	}
	return e;
}
static char *tx_pad(char *o, const Tx &t, size_t k) { // the rules of applyFormatSpec (stdlib/builtins.cpp)
	char b[24];
	const char *p = t.p;
	if (!p) { tx_num(b, t.v, k); p = b; }
	size_t fill = t.w - k, before = t.a == '<' ? 0 : t.a == '^' ? fill / 2 : fill;
	char z = t.z;
	if (t.a == '=' || t.a == '0') {
		const bool neg = k && *p == '-';
		if (t.a == '0' && !(k > neg && p[neg] >= '0' && p[neg] <= '9')) z = ' '; // inf and nan are filled with spaces
		else if (neg) { *o++ = '-'; p++; k--; }
	}
	memset(o, z, before);
	o = tx_copy(o + before, p, k);
	memset(o, z, fill - before);
	return o + (fill - before);
}
static inline char *tx_put(char *o, std::initializer_list<Tx> l) {
	for (const Tx &t : l) {
		const size_t k = tx_body(t);
		if (__builtin_expect(k < t.w, 0)) o = tx_pad(o, t, k);
		else o = t.p ? tx_copy(o, t.p, k) : tx_num(o, t.v, k);
	}
	return o;
}
// n more characters behind d, which has room for them (libstdc++ 14 and later: without filling them with zeros first)
template <class S> static inline auto tx_fill_at(S &d, size_t old, size_t n, std::initializer_list<Tx> l, int) -> decltype(d.__resize_and_overwrite(n, std::declval<size_t (*)(char *, size_t)>())) {
	d.__resize_and_overwrite(old + n, [&](char *o, size_t) { tx_put(o + old, l); return old + n; });
}
template <class S> static inline void tx_fill_at(S &d, size_t old, size_t n, std::initializer_list<Tx> l, long) {
	d.resize(old + n);
	tx_put(&d[old], l);
}
static inline void tx_fill(std::string &d, size_t n, std::initializer_list<Tx> l) { tx_fill_at(d, d.size(), n, l, 0); }
void put_i(std::string &d, i64 v) { text_add(d, {v}); }
std::string text(std::initializer_list<Tx> l) {
	const size_t n = tx_len(l);
	std::string r;
	if (n > r.capacity()) r.reserve(n);
	tx_fill(r, n, l);
	return r;
}
void text_add(std::string &d, std::initializer_list<Tx> l) {
	const size_t n = tx_len(l);
	if (__builtin_expect(d.capacity() - d.size() >= n, 1)) { tx_fill(d, n, l); return; }
	std::string r; // the old text goes last: a piece may lie in it
	r.reserve(std::max(d.size() + n, 2 * d.capacity()));
	r.append(d);
	tx_fill(r, n, l);
	d.swap(r);
}
std::string fmt_fix(double x, int prec) { // what "%.*f" prints; a nan has no sign
	if (std::isnan(x)) return "nan";
	char b[1400]; // 309 digits, a sign, a point and at most 1000 decimals (the emitter checks prec)
#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
	return std::string(b, std::to_chars(b, b + sizeof b, x, std::chars_format::fixed, prec).ptr);
#else
	return std::string(b, (size_t)snprintf(b, sizeof b, "%.*f", prec, x));
#endif
}
std::string fmt_li(const std::vector<i64> &v) {
	std::string r = "[";
	for (size_t i = 0; i < v.size(); i++) r += (i ? ", " : "") + std::to_string(v[i]);
	return r + "]";
}
std::string fmt_lf(const std::vector<double> &v) {
	std::string r = "[";
	for (size_t i = 0; i < v.size(); i++) r += (i ? ", " : "") + fmt_f(v[i]);
	return r + "]";
}
std::string fmt_lb(const std::vector<B8> &v) {
	std::string r = "[";
	for (size_t i = 0; i < v.size(); i++) r += std::string(i ? ", " : "") + (v[i] ? "true" : "false");
	return r + "]";
}

// ------------------------------------------------------------------------------------------------ strings and lists
void check_rep(size_t n, I k) {
	if (k.b) raise("MemoryError", "List repetition too large");
	if (k.v > 0 && n > 0 && (uint64_t)k.v > 50000000ULL / n) raise("MemoryError", "List repetition too large");
}
std::string str_mul(const std::string &s, I n) {
	if (n.b) raise("MemoryError", "String repetition too large");
	std::string r;
	if (n.v > 1000000) raise("MemoryError", "String repetition too large"); // the VM's limit: a count, whatever the size of the text
	if (n.v > 0) {
		if (s.size() == 1) return std::string((size_t)n.v, s[0]);
		size_t total = s.size() * (size_t)n.v;
		r.reserve(total);
		r += s;
		while (r.size() < total) r.append(r, 0, std::min(r.size(), total - r.size())); // doubling
	}
	return r;
}
size_t at_idx_big(I i, size_t n, int line, int col) {
	if (i.b) { big_free(i.b); raise_index(line, col); }
	return at_idx(i.v, n, line, col);
}
[[noreturn]] void raise_index_w(int line, int col) { raise("IndexError", "List assignment index out of range", line, col); }
[[noreturn]] void raise_bitset_index(int line, int col) { raise("IndexError", "BitSet index out of range", line, col); } // D187: the texts of Collections.BitSet
[[noreturn]] void raise_om_key(const std::string &repr, int line, int col) { raise("KeyError", "OrderedMap: key not found: " + repr, line, col); }
[[noreturn]] void raise_om_empty(int line, int col) { raise("KeyError", "OrderedMap: the map is empty", line, col); }
[[noreturn]] void raise_om_nan(int line, int col) { raise("ValueError", "OrderedMap: a nan key has no place in the order", line, col); }
[[noreturn]] void raise_sa_len(const char *type, size_t have, size_t want, int line, int col) { raise("ValueError", std::string(type) + ": the list has " + std::to_string(have) + " element" + (have == 1 ? "" : "s") + ", not " + std::to_string(want), line, col); }
[[noreturn]] void raise_bitset_shift(int line, int col) { raise("ValueError", "BitSet: negative shift", line, col); }
[[noreturn]] void raise_bitset_fit(uint64_t v, size_t n, int line, int col) { raise("OverflowError", "BitSet: " + std::to_string(v) + " does not fit " + std::to_string(n) + " bits", line, col); }
bool slice_bounds(I a, I b, bool inclusive, I c, size_t n, int64_t &lo, int64_t &hi, int64_t &step, int line, int col) {
	// the VM builds a range a..b..step first, then slices with lo = a, hi = b (+1 when inclusive)
	const int64_t lim = 9007199254740992LL;
	if (a.b || b.b || c.b || a.v > lim || a.v < -lim || b.v > lim || b.v < -lim || c.v > lim || c.v < -lim) raise("OverflowError", "range bound is too large (limit 2**53)", line, col);
	int64_t start = a.v, end = b.v, len = (int64_t)n;
	step = c.v;
	if (step == 0) raise("ValueError", "range step must not be zero", line, col);
	bool valid = step > 0 ? (inclusive ? start <= end : start < end) : (inclusive ? start >= end : start > end);
	if (!valid && step < 0) return false;
	if (valid && step < 0) raise("IndexError", "A range used as an index must be a non-empty integer range with a positive step", line, col);
	// ruling 10 (2026-12-14): the bounds are slice bounds, a negative one counts from the back; a range that runs backwards selects nothing
	hi = end + (inclusive ? 1 : 0);
	lo = start;
	if (inclusive && end == -1) hi = len; // `a[1...-1]` reaches the last element
	if (lo < 0) lo += len;
	if (hi < 0) hi += len;
	if (lo < 0) lo = 0;
	if (hi < 0) hi = 0;
	if (lo > len) lo = len;
	if (hi > len) hi = len;
	return true;
}
std::string str_slice(const std::string &s, I a, I b, bool inclusive, I c, int line, int col) {
	int64_t lo, hi, step;
	if (!slice_bounds(a, b, inclusive, c, s.size(), lo, hi, step, line, col)) return std::string();
	std::string r;
	for (int64_t i = lo; i < hi; i += step) r += s[(size_t)i];
	return r;
}
SliceRun slice_idx(size_t n, bool ha, I a, bool hb, I b, bool hc, I c, int line, int col) {
	// the VM's buildSlice and getSliceIndices (vm_ops.cpp): a bound or step that outgrew the int range is an error
	const bool big = a.b || b.b || c.b, sa = ha, sb = hb;
	if (a.b) big_free(a.b);
	if (b.b) big_free(b.b);
	if (c.b) big_free(c.b);
	if (big) raise("TypeError", "Slice bounds and steps must be int, got bigint()", line, col);
	int64_t len = (int64_t)n, step = hc ? c.v : 1;
	if (step == 0) raise("ValueError", "Slice step cannot be zero", line, col);
	int64_t start, end;
	if (step > 0) { start = sa ? a.v : 0; end = sb ? b.v : len; }
	else { start = sa ? a.v : len - 1; end = sb ? b.v : -1; }
	if (sa && start < 0) start += len;
	if (sb && end < 0) end += len;
	if (step > 0) {
		if (start < 0) start = 0;
		if (end < 0) end = 0;
		if (start > len) start = len;
		if (end > len) end = len;
	} else {
		if (start > len - 1) start = len - 1;
		if (end > len - 1) end = len - 1;
		if (start < -1) start = -1;
		if (end < -1) end = -1;
	}
	// start is inside the sequence whenever anything is selected, so the positions are start, start + step, ...
	if (step > 0) return {start, step, end > start ? (size_t)((end - start - 1) / step + 1) : 0};
	return {start, step, start > end ? (size_t)((uint64_t)(start - end - 1) / (0 - (uint64_t)step) + 1) : 0};
}
bool str_has(const std::string &needle, const std::string &s) { return s.find(needle) != std::string::npos; }
void range_odd(i64 a, i64 b, i64 s, int line, int col, bool call) {
	const i64 lim = (i64)1 << 53;
	if (a > lim || a < -lim || b > lim || b < -lim || s > lim || s < -lim) raise("OverflowError", "range bound is too large (limit 2**53)", line, col);
	if (s == 0) raise("ValueError", call ? "range() step must not be zero" : "range step must not be zero", line, col);
}

// list(a..b..s): the VM makes the range value (bounds checked), then converts it (more than a million steps is a MemoryError)
std::vector<i64> range_list(I a, I b, I s, bool inclusive, int line, int col, bool call) {
	const i64 lim = (i64)1 << 53;
	if (a.b || b.b || s.b || a.v > lim || a.v < -lim || b.v > lim || b.v < -lim || s.v > lim || s.v < -lim) raise("OverflowError", "range bound is too large (limit 2**53)", line, col);
	if (s.v == 0) raise("ValueError", call ? "range() step must not be zero" : "range step must not be zero", line, col);
	double st = (double)s.v, start = (double)a.v, end = (double)b.v;
	std::vector<i64> r;
	if ((st > 0 && start > end) || (st < 0 && start < end)) return r;
	if (std::abs(end - start) / std::abs(st) > 1000000) raise("MemoryError", "MemoryError: Range too large to convert to list", line, col);
	for (double cur = start;; cur += st) {
		bool cond = st > 0 ? (inclusive ? cur <= end : cur < end) : (inclusive ? cur >= end : cur > end);
		if (!cond) break;
		r.push_back((i64)cur);
	}
	return r;
}

// ------------------------------------------------------------------------------------------------ int | float
static Num numOf(const Value &v0) {
	Value v = v0;
	if (v.type == ValueType::REFERENCE && v.get_ptr_safe()) v = *v.get_ptr_safe();
	if (v.type == ValueType::FLOAT) return Num(v.fVal);
	return Num(fromValue(v));
}
Num nbin(int op, const Num &a, const Num &b, int line, int col) {
	if (!a.isF && !b.isF) {
		I x = clone(a.i), y = clone(b.i);
		switch (op) {
		case ADD: return Num(add(x, y));
		case SUB: return Num(sub(x, y));
		case MUL: return Num(mul(x, y));
		case FDIV: return Num(fdiv(x, y, line, col));
		case MOD: return Num(mod(x, y, line, col));
		case DIV: return Num(divi(x, y, line, col));
		default: { // POW: the VM's operator (a negative exponent gives a float)
			Value p = valBin(TokenType::POW, toValue(x), toValue(y), line, col);
			if (x.b) big_free(x.b);
			if (y.b) big_free(y.b);
			return numOf(p);
		}
		}
	}
	if (a.isF && b.isF) {
		switch (op) {
		case ADD: return Num(a.f + b.f);
		case SUB: return Num(a.f - b.f);
		case MUL: return Num(a.f * b.f);
		case DIV: return Num(divf(a.f, b.f, line, col));
		case MOD: return Num(fmodf_(a.f, b.f, line, col));
		case FDIV: return Num(ffloor(a.f, b.f, line, col));
		default: return Num(powf_(a.f, b.f, line, col));
		}
	}
	bool flip = a.isF; // the int operand is the right one
	I iv = clone(flip ? b.i : a.i);
	double fv = flip ? a.f : b.f;
	if (op == FDIV) return Num(mixfloor(iv, fv, flip, line, col));
	return Num(mixd(op, iv, fv, flip, line, col));
}
bool ncmp(int op, const Num &a, const Num &b) {
	if (!a.isF && !b.isF) {
		I x = clone(a.i), y = clone(b.i);
		return op == 0 ? lt(x, y) : op == 1 ? le(x, y) : op == 2 ? gt(x, y) : ge(x, y);
	}
	if (a.isF && b.isF) return op == 0 ? a.f < b.f : op == 1 ? a.f <= b.f : op == 2 ? a.f > b.f : a.f >= b.f;
	if (a.isF) return cmp_fi(op, a.f, clone(b.i));
	return cmp_if(op, clone(a.i), b.f);
}
bool nstrict(const Num &a, const Num &b) {
	if (a.isF != b.isF) return false;
	if (a.isF) return a.f == b.f;
	return ieq(clone(a.i), clone(b.i));
}
bool ntruthy(const Num &a) { return a.isF ? a.f != 0.0 : itruthy(clone(a.i)); }
Num nneg(const Num &a) { return a.isF ? Num(fneg(a.f)) : Num(neg(clone(a.i))); }
std::string fmt_num(const Num &a) { return a.isF ? fmt_f(a.f) : fmt_i(clone(a.i)); }

// ------------------------------------------------------------------------------------------------ boxed values
static Value *vp(const V &v) { return static_cast<Value *>(v.p); }
// Freeing a heap value can run a library object's __destruct__, and an object in a collector list touches its neighbours there: both need the bridge lock. A string outside the lists needs nothing (its
// reference count is atomic once a second thread runs), nor does a bytes or a file. The VM's collector never runs in a strict native program, so only objects made before its start, or by a
// library built with an older y--, are in the list.
static bool needs_bridge(const Value &v) { return v.ref && ((v.type != ValueType::STRING && v.type != ValueType::BYTES && v.type != ValueType::FILE) || v.ref->gc_next || v.ref->gc_prev); }
static void unlist(const Value &v) { // v: a string this thread has just made (nobody else refers to it)
	if (v.type != ValueType::STRING || v.ref.use_count() != 1) return;
	HeapObject *h = v.ref.get();
	if (g_hot.gcHead == h) g_hot.gcHead = h->gc_next;
	else if (!h->gc_prev) return;
	if (h->gc_prev) h->gc_prev->gc_next = h->gc_next;
	if (h->gc_next) h->gc_next->gc_prev = h->gc_prev;
	h->gc_next = h->gc_prev = nullptr;
}
V::V() : p(new Value(Value::None())) {}
V::V(const V &o) : p((bridge::Guard(needs_bridge(*vp(o))), new Value(*vp(o)))) {}
V &V::operator=(const V &o) {
	if (this != &o) {
		bridge::Guard g(needs_bridge(*vp(*this)) || needs_bridge(*vp(o)));
		delete vp(*this);
		p = new Value(*vp(o));
	}
	return *this;
}
V::~V() {
	if (!p) return;
	bridge::Guard g(needs_bridge(*vp(*this)));
	delete static_cast<Value *>(p);
}
static V mk(const Value &x) {
	V v;
	*vp(v) = x;
	return v;
}
static V mk(Value &&x) {
	V v;
	*vp(v) = std::move(x);
	return v;
}
V V::i(i64 x) { return mk(Value::Int(x)); }
V V::I_(I x) { V r = mk(toValue(x)); if (x.b) big_free(x.b); return r; } // consumes the box of x
V V::f(double x) { return mk(Value::Float(x)); }
static const Value &deref(const V &v);
namespace fx {
std::string fmt_f32(float x) { return formatNumber((double)x, true); }
V vfx(uint8_t kind, int64_t bits) { return mk(Value::Fixed(kind, bits)); }
V vfxf(uint8_t kind, double d) { return mk(Value::FixedFloat(kind, d)); }
int64_t as_fx_bits(const V &v) { return deref(v).iVal; }
double as_fx_d(const V &v) { return deref(v).fVal; }
} // namespace fx
V V::b(bool x) { return mk(Value::Bool(x)); }
V V::s(const std::string &x) {
	Value v = Value::String(x);
	unlist(v);
	return mk(v);
}
V V::none() { return mk(Value::None()); }
V V::li(const std::vector<i64> &x) {
	std::vector<Value> e;
	e.reserve(x.size());
	for (auto q : x) e.push_back(Value::Int(q));
	return mk(Value::List(e));
}
V V::lf(const std::vector<double> &x) {
	std::vector<Value> e;
	e.reserve(x.size());
	for (auto q : x) e.push_back(Value::Float(q));
	return mk(Value::List(e));
}
V V::lb(const std::vector<B8> &x) {
	std::vector<Value> e;
	e.reserve(x.size());
	for (auto q : x) e.push_back(Value::Bool(q != 0));
	return mk(Value::List(e));
}
V V::newlist() { return mk(Value::List(std::vector<Value>())); }
int V::tag(const V &v) {
	const Value *x = vp(v);
	if (x->type == ValueType::REFERENCE && x->get_ptr_safe()) x = x->get_ptr_safe();
	switch (x->type) {
	case ValueType::NONE: return 0;
	case ValueType::INT: return 1;
	case ValueType::BIGINT: return 2;
	case ValueType::FLOAT: return 3;
	case ValueType::BOOL: return 4;
	case ValueType::STRING: return 5;
	default: return -1;
	}
}
int V::form(const V &v) {
	const Value &x = deref(v);
	return x.type == ValueType::BYTES ? 6 : x.type == ValueType::LIST ? 7 : x.type == ValueType::DICT ? 8 : tag(v);
}
bool V::is_none(const V &v) { return vp(v)->type == ValueType::NONE; }
bool V::is_float(const V &v) { const Value *x = vp(v); if (x->type == ValueType::REFERENCE && x->get_ptr_safe()) x = x->get_ptr_safe(); return x->type == ValueType::FLOAT; }
V V::native(std::function<V(const std::vector<V> &)> f, size_t takes, const char *name) {
	return mk(Value::Native([f, takes, name](const std::vector<Value> &a, int line, int col) -> Value {
		if (a.size() < takes) throw MissingArgumentError("Missing required argument " + std::to_string(a.size() + 1) + " of " + std::to_string(takes), line, col);
		if (a.size() > takes) throw TooManyArgumentsError("Too many arguments: '" + std::string(*name ? name : "<lambda>") + "' takes " + std::to_string(takes) + " but " + std::to_string(a.size()) + " were given", line, col);
		std::vector<V> v;
		v.reserve(a.size());
		for (const Value &x : a) v.push_back(mk(x));
		bridge::Release rel; // the callback is y-- code of this program: it may park or take a long time, and it may call the bridge again
		static const std::vector<const char *> any = {""};
		try {
			std::optional<TryReg> caught; // (no object is swept while the library may still take the error)
			if (in_library) caught.emplace(&any);
			V r = f(v);
			return *vp(r);
		} catch (const Error &e) {
			throw CarriedError(le(e), e);
		}
	}));
}
V V::slice(const V &lo, const V &hi, const V &step) { return mk(Value::Slice(*vp(lo), *vp(hi), *vp(step))); }
V V::tup(const std::vector<V> &e) {
	std::vector<Value> x;
	x.reserve(e.size());
	for (auto &q : e) x.push_back(*vp(q));
	return mk(Value::Tuple(x));
}
size_t V::tlen(const V &t) { return static_cast<TupleObject *>(vp(t)->ref.get())->elements.size(); }
V V::tat(const V &t, size_t i) { return mk(static_cast<TupleObject *>(vp(t)->ref.get())->elements[i]); }
void V::push(V &list, const V &e) { static_cast<ListObject *>(vp(list)->ref.get())->elements.push_back(*vp(e)); }
size_t V::len(const V &list) { return static_cast<ListObject *>(vp(list)->ref.get())->elements.size(); }
V V::at(const V &list, size_t i) { return mk(static_cast<ListObject *>(vp(list)->ref.get())->elements[i]); }
V V::dict_keys(const V &d) { V r = newlist(); for (auto &kv : static_cast<DictObject *>(vp(d)->ref.get())->items) push(r, mk(kv.first)); return r; } // the entries in the VM table's order; dict_vals the same
V V::newdict() { auto d = std::make_shared<DictObject>(); return mk(Value::Dict(d->items)); }
void V::dict_put(V &d, const V &k, const V &v) { static_cast<DictObject *>(vp(d)->ref.get())->items[*vp(k)] = *vp(v); }
V V::dict_vals(const V &d) { V r = newlist(); for (auto &kv : static_cast<DictObject *>(vp(d)->ref.get())->items) push(r, mk(kv.second)); return r; }
std::string V::str(const V &v) {
	const Value &x = *vp(v);
	bridge::Guard g(x.ref != nullptr); // __display__ of an object is VM code
	if (x.type == ValueType::SLICE) { // the VM prints a slice as `<slice 1:3>` (its valueToString has no case for it)
		auto *sl = static_cast<SliceObject *>(x.ref.get());
		auto part = [](const Value &y) { return y.type == ValueType::NOTYPE || y.type == ValueType::NONE ? std::string() : valueToString(y); };
		return "<slice " + part(sl->start) + ":" + part(sl->end) + (part(sl->step).empty() ? "" : ":" + part(sl->step)) + ">";
	}
	return valueToString(x);
}
static const Value &deref(const V &v) {
	const Value *x = vp(v);
	if (x->type == ValueType::REFERENCE && x->get_ptr_safe()) x = x->get_ptr_safe();
	return *x;
}
I as_I(const V &v) { return fromValue(*vp(v)); }
double as_f(const V &v) {
	const Value &x = deref(v);
	if (x.type == ValueType::FLOAT) return x.fVal;
	if (x.type == ValueType::INT) return (double)x.iVal;
	if (x.type == ValueType::FIXED) return x.fVal; // a float64 place
	return x.asFloat();
}
bool as_b(const V &v) { return deref(v).isTruthy(); }
std::string as_s(const V &v) {
	const Value &x = deref(v);
	bridge::Guard g(x.ref != nullptr);
	if (x.type == ValueType::STRING) return x.asString();
	return valueToString(x);
}
std::string as_s(V &&v) {
	Value &x = *vp(v);
	if (x.type == ValueType::STRING && x.ref.use_count() == 1)
		if (auto *s = static_cast<StringObject *>(x.ref.get()); !s->literal) return std::move(s->value);
	return as_s(static_cast<const V &>(v));
}
template <class T, class F> static std::vector<T> asList(const V &v, F conv) {
	const Value &x = deref(v);
	std::vector<T> r;
	if (x.type == ValueType::STRING && x.asString().empty()) return r; // `"".map(fn)` with `fn -> int`: a native callable has no declared result to look at
	if (x.type != ValueType::LIST) raise("TypeError", "internal: expected a list from the library, got " + typeSpecName(x.type));
	auto *l = static_cast<ListObject *>(x.ref.get());
	r.reserve(l->elements.size());
	for (const Value &e : l->elements) r.push_back(conv(e));
	return r;
}
std::vector<i64> as_li(const V &v) {
	return asList<i64>(v, [](const Value &e) {
		I x = fromValue(e);
		if (x.b) raise_big(x.b, S_ELEM, "", 0, 0);
		return x.v;
	});
}
std::vector<double> as_lf(const V &v) {
	return asList<double>(v, [](const Value &e) { return e.type == ValueType::INT ? (double)e.iVal : e.asFloat(); });
}
std::vector<B8> as_lb(const V &v) { return asList<B8>(v, [](const Value &e) { return (B8)e.isTruthy(); }); }
void read_back(const V &v, std::string &dst) { dst = as_s(v); }
void read_back(const V &v, std::vector<i64> &dst) { dst = as_li(v); }
void read_back(const V &v, std::vector<double> &dst) { dst = as_lf(v); }
void read_back(const V &v, std::vector<B8> &dst) { dst = as_lb(v); }

// a method of an object of a library class (a native method of the class, called as the VM's OP_INVOKE does: self, the class, the arguments)
static Value instance_call(const Value &self, const char *name, std::initializer_list<V> args, int line, int col) {
	YS_BRIDGE;
	InLibrary lib;
	auto *inst = static_cast<InstanceObject *>(self.ref.get());
	for (auto *k : inst->klass->mro) {
		auto it = k->methods.find(name);
		if (it == k->methods.end()) continue;
		if (it->second.func.type != ValueType::NATIVE_FUNCTION) break;
		Value cls;
		cls.type = ValueType::CLASS;
		cls.ref = std::shared_ptr<HeapObject>(inst->klass, [](HeapObject *) {});
		std::vector<Value> a;
		a.reserve(args.size() + 2);
		a.push_back(self);
		a.push_back(cls);
		for (const V &x : args) a.push_back(*vp(x));
		return static_cast<NativeFunctionObject *>(it->second.func.ref.get())->func(a, line, col);
	}
	throw AttributeError(std::string("object has no method '") + name + "'", line, col);
}
struct CallDone { ~CallDone() { if (g_concNative.call_done) g_concNative.call_done(); } }; // first in a function: after the lock went back
static Interpreter &interp_of_file_calls() { // (the file methods do not look at it)
	static std::atomic<Interpreter *> in{nullptr};
	if (!in.load(std::memory_order_acquire)) { YS_BRIDGE; in.store(&boot().interp, std::memory_order_release); }
	return *in.load(std::memory_order_acquire);
}
static bool plain_args(std::initializer_list<V> args) { // numbers, None, texts and bytes: nothing of the interpreter is behind them
	for (const V &x : args) {
		const Value &v = *vp(x);
		if (v.ref && v.type != ValueType::STRING && v.type != ValueType::BYTES) return false;
	}
	return true;
}
// the methods of an open file that touch its stream and nothing of the interpreter: a task reads and writes its file without the bridge lock (a FileStream never crosses to another task)
static bool lock_free_file(const Value &recv, const char *name, std::initializer_list<V> args) {
	if (recv.type != ValueType::FILE) return false;
	static constexpr const char *names[] = {"read", "read_line", "write", "close", "write_bytes", "flush", "read_bytes", "read_raw", "seek", "tell", "is_open"};
	for (const char *n : names) if (std::strcmp(n, name) == 0) return plain_args(args);
	return false;
}
V call_method(V &recv, const char *name, std::initializer_list<V> args, int line, int col) {
	CallDone done_;
	bridge::Guard ys_bridge_guard_(!bridge::g_on || !lock_free_file(*vp(recv), name, args));
	GUARD(line, col, {
		if (vp(recv)->type == ValueType::INSTANCE) return mk(instance_call(*vp(recv), name, args, line, col));
		const Value *t = vp(recv);
		while (t->type == ValueType::REFERENCE && t->get_ptr_safe()) t = t->get_ptr_safe();
		if (t->type == ValueType::FILE) { // the VM's own file methods, without the method-call node
			const Value file = *t; // (the call may wait for another task, which can give the variable another value)
			fileGate(file, name, line, col);
			Value av[2], out;
			size_t n = 0;
			for (const V &x : args) {
				if (n < 2) av[n] = *vp(x);
				n++;
			}
			if (fileOp(file, name, av, n, line, col, out) || fileWriteBytes(file, name, av, n, line, col, out)) return mk(std::move(out));
			if (extFileCall(interp_of_file_calls(), file, name, args.size(), [&](size_t i) -> const Value & { return *vp(args.begin()[i]); }, line, col, out)) return mk(out);
		}
		Boot &b = boot();
		std::vector<ValueExpr> holders;
		holders.reserve(args.size());
		std::vector<Expr *> exprs;
		for (const V &a : args) holders.emplace_back(*vp(a));
		exprs.reserve(holders.size());
		for (auto &h : holders) exprs.push_back(&h);
		ValueExpr obj(*vp(recv));
		MethodCallExpr call(&obj, name, exprs);
		call.line = line;
		call.col = col;
		Value r = b.interp.Resolve_methods(&call);
		return mk(r);
	});
	return V();
}
V get_field(V &recv, const char *name, int line, int col) {
	YS_BRIDGE;
	GUARD(line, col, {
		if (vp(recv)->type != ValueType::INSTANCE) throw AttributeError(std::string("object has no field '") + name + "'", line, col);
		auto *inst = static_cast<InstanceObject *>(vp(recv)->ref.get());
		auto it = inst->fields.find(name);
		if (it == inst->fields.end()) throw AttributeError(std::string("'") + inst->klass->name + "' object has no attribute '" + name + "'", line, col);
		V r = mk(it->second);
		if (vp(recv)->isConst) set_const(r); // what a const object holds is const
		return r;
	});
	return V();
}
void set_field(V &recv, const char *name, const V &val, int line, int col) {
	YS_BRIDGE;
	GUARD(line, col, {
		Value obj = *vp(recv);
		if (obj.isConst || obj.frozen) throw ConstError(std::string("Cannot change property '") + name + "' of a const object", line, col);
		if (obj.type == ValueType::REFERENCE) {
			if (obj.get_ptr_safe() == nullptr) throw RuntimeError("Null pointer dereference.", line, col);
			obj = *(obj.get_ptr_safe());
		}
		if (obj.type != ValueType::INSTANCE) throw AttributeError(std::string("object has no field '") + name + "'", line, col);
		auto *inst = static_cast<InstanceObject *>(obj.ref.get());
		Value v = *vp(val);
		auto it = inst->fields.find(name);
		if (it != inst->fields.end()) v.isLocked = it->second.isLocked;
		inst->fields[name] = v;
	});
}
void set_const(V &v) {
	if (vp(v)->type == ValueType::INSTANCE) vp(v)->isConst = true;
}
bool obj_truthy(const V &v) {
	const Value &x = *vp(v);
	if (x.type == ValueType::INSTANCE) { // a hook of the library's class answers for the object
		const auto *inst = static_cast<InstanceObject *>(x.ref.get());
		if (inst->klass && inst->klass->methods.count("__to_bool__")) return vp(call_method(const_cast<V &>(v), "__to_bool__", {}, 0, 0))->isTruthy();
	}
	return x.isTruthy();
}
V reflect_ref(const V &v) {
	auto cell = std::make_shared<ListObject>();
	cell->elements.push_back(*vp(v));
	Value r = Value::Reference(&cell->elements[0], cell);
	r.isConst = true;
	return mk(r);
}
V named_arg(const char *name, const V &value) {
	Value p = Value::Paired({{Value::String(name), *vp(value)}});
	static_cast<PairedObject *>(p.ref.get())->pct = true;
	return mk(std::move(p));
}
V make_ref(V &target) { return mk(Value::Reference(vp(target), nullptr)); }
// A built-in that only reads scalar arguments (or the type / length of a container) touches no interpreter state: it runs without the bridge lock, from a per-thread copy of the built-in's
// function value (the environment is read once per thread, under the lock). Everything else (an object argument can run __display__ / __eq__, a callable argument is y-- code) takes the lock.
static bool lock_free_builtin(const char *name, std::initializer_list<V> args) {
	static const std::set<std::string> scalarOnly = {"int", "float", "string", "bool", "abs", "round", "chr", "ord", "divmod", "clamp", "__format__"};
	static const std::set<std::string> structural = {"typeof", "length"};
	bool sc = scalarOnly.count(name) != 0;
	if (!sc && !structural.count(name)) return false;
	for (const V &x : args) {
		const Value &v = *vp(x);
		if (v.type == ValueType::INSTANCE || v.type == ValueType::FUNCTION || v.type == ValueType::NATIVE_FUNCTION || v.type == ValueType::CLASS || v.type == ValueType::REFERENCE) return false;
		if (sc && v.ref != nullptr && v.type != ValueType::STRING) return false;
	}
	return true;
}
V call_func(const char *name, std::initializer_list<V> args, int line, int col) {
	CallDone done_;
	const bool free_ = bridge::g_on && lock_free_builtin(name, args);
	bridge::Guard guard(!free_);
	GUARD(line, col, {
		Value f;
		if (free_) {
			static thread_local std::map<std::string, Value> cache;
			auto it = cache.find(name);
			if (it == cache.end()) {
				YS_BRIDGE;
				it = cache.emplace(name, boot().interp.env->get(name)).first;
			}
			f = it->second;
		} else
			f = boot().interp.env->get(name);
		std::vector<Value> a;
		for (const V &x : args) a.push_back(*vp(x));
		if (f.type == ValueType::NATIVE_FUNCTION) return mk(static_cast<NativeFunctionObject *>(f.ref.get())->func(a, line, col));
		raise("InternalError", std::string("strict native: '") + name + "' is not a built-in function");
	});
	return V();
}
std::string input_line(const std::string &prompt, int line, int col) {
	if (g_concActive || bridge::g_on) return as_s(call_func("input", {V::of(prompt)}, line, col)); // tasks wait for the line without blocking the others
	std::cout << prompt;
	std::cout.flush();
	if (std::cin.fail()) std::cin.clear();
	std::string l;
	if (!std::getline(std::cin, l)) raise("EOFError", "input ended: no more lines to read", line, col);
	return l;
}
// a new namespace of the built-in module `top` (its functions are made here: a few microseconds)
static Value bind_builtin(const std::string &top) {
	auto scratch = std::make_shared<Env>();
	boot().interp.resolveImport(top, {}, scratch);
	return scratch->get(top);
}
// the namespace of module `top`, bound once like the VM's import: a built-in module into a scratch environment, a library loaded from a shared
// object (docs/libraries.md) into the globals (its enums inherit Enum from there)
static Value module_ns(const std::string &top) {
	YS_BRIDGE;
	Boot &b = boot();
	static std::map<std::string, Value> bound;
	auto it = bound.find(top);
	if (it != bound.end()) return it->second;
	if (b.interp.builtinModule(top)) return bound[top] = bind_builtin(top);
	b.interp.resolveImport(top, {}, b.interp.env);
	return bound[top] = b.interp.env->get(top);
}
// `KitTest.Pt` -> the class Pt inside the namespace KitTest (a library's class or enum)
static Value module_path(const std::string &full) {
	YS_BRIDGE;
	std::string top = full.substr(0, full.find('.'));
	Value m = module_ns(top);
	for (size_t at = top.size(); at < full.size() && m.type == ValueType::CLASS;) {
		size_t nx = full.find('.', at + 1);
		auto &sf = static_cast<ClassObject *>(m.ref.get())->staticFields;
		auto nit = sf.find(full.substr(at + 1, nx == std::string::npos ? nx : nx - at - 1));
		if (nit == sf.end()) break;
		m = nit->second;
		at = nx == std::string::npos ? full.size() : nx;
	}
	return m;
}
// `Buffer(8)` of a library class: the VM's own OP_CALL on the class value (the same chunk the kit's Caller runs)
static Value construct_instance(const Value &cls, const std::vector<Value> &a, int line, int col) {
	YS_BRIDGE;
	Boot &b = boot();
	Chunk ch;
	ch.write(OpCode::OP_CALL, line, col);
	ch.write((uint8_t)a.size(), line, col);
	ch.write(OpCode::OP_RETURN, line, col);
	VM vm;
	vm.globals = b.interp.env;
	vm.methodResolver = [&b](MethodCallExpr *m) { return b.interp.Resolve_methods(m); };
	vm.importResolver = [&b](std::string l, std::vector<std::string> s, std::shared_ptr<Env> te) { b.interp.resolveImport(l, s, te); };
	for (const Value &x : a) vm.stack.push_back(x);
	vm.stack.push_back(cls);
	vm.run(ch);
	return vm.stack.empty() ? Value::None() : vm.stack.back();
}
// Json, Hash, Encoding and Csv only read their arguments and build new values (src/stdlib/json.cpp, stdlib2.cpp: no interpreter state, no y-- code; the hashes of a file wait for the
// disk and keep the lock): with several workers they run without the bridge lock, from a namespace of this thread's own (the reference counts of a shared one are not atomic)
static const Value *lock_free_mod(const char *mod, const char *fn, std::initializer_list<V> args) {
	if (!bridge::g_on) return nullptr;
	static constexpr const char *names[] = {"Json", "Hash", "Encoding", "Csv", "FileStream"};
	size_t i = 0;
	while (i < std::size(names) && std::strcmp(mod, names[i]) != 0) i++;
	if (i == std::size(names) || (i == 1 && std::strstr(fn, "_file"))) return nullptr;
	if (i == 4 && (std::strcmp(fn, "open") || !plain_args(args))) return nullptr; // (a Path is an object)
	static thread_local Value spaces[std::size(names)];
	Value &ns = spaces[i];
	if (ns.type != ValueType::CLASS) {
		YS_BRIDGE;
		ns = bind_builtin(names[i]);
	}
	auto &sf = static_cast<ClassObject *>(ns.ref.get())->staticFields;
	auto it = sf.find(fn);
	return it != sf.end() && it->second.type == ValueType::NATIVE_FUNCTION ? &it->second : nullptr;
}
V call_mod(const char *mod, const char *fn, std::initializer_list<V> args, int line, int col) {
	CallDone done_;
	if (const Value *f = lock_free_mod(mod, fn, args))
		GUARD(line, col, {
			std::vector<Value> a;
			a.reserve(args.size());
			for (const V &x : args) a.push_back(*vp(x));
			Value r = static_cast<NativeFunctionObject *>(f->ref.get())->func(a, line, col);
			unlist(r);
			return mk(r);
		});
	// the function a call site resolved, found again by the addresses of its two literals (the same text at the same address is the same function; the module namespace keeps it alive)
	struct Hit { const char *mod, *fn; NativeFunctionObject *f; };
	static thread_local Hit hits[64];
	Hit &hit = hits[((uintptr_t)fn >> 3 ^ (uintptr_t)mod >> 5) & 63];
	YS_BRIDGE;
	InLibrary lib;
	GUARD(line, col, {
		std::vector<Value> a;
		a.reserve(args.size() + 2);
		for (const V &x : args) a.push_back(*vp(x));
		if (hit.f && hit.mod == mod && hit.fn == fn) return mk(hit.f->func(a, line, col));
		Value m = module_path(mod);
		if (m.type == ValueType::CLASS) {
			auto *cls = static_cast<ClassObject *>(m.ref.get());
			auto it = cls->staticFields.find(fn);
			if (it != cls->staticFields.end() && it->second.type == ValueType::NATIVE_FUNCTION) {
				hit = {mod, fn, static_cast<NativeFunctionObject *>(it->second.ref.get())};
				return mk(hit.f->func(a, line, col));
			}
			if (it != cls->staticFields.end() && it->second.type == ValueType::CLASS) return mk(construct_instance(it->second, a, line, col)); // a library class: its constructor
			for (auto *k : cls->mro) { // `Shade.names()`: a native method of Enum, called on the class (the VM passes a placeholder, the class, the arguments)
				auto mi = k->methods.find(fn);
				if (mi == k->methods.end() || mi->second.func.type != ValueType::NATIVE_FUNCTION) continue;
				a.insert(a.begin(), {Value::None(), m});
				return mk(static_cast<NativeFunctionObject *>(mi->second.func.ref.get())->func(a, line, col));
			}
		}
		raise("InternalError", std::string("strict native: ") + mod + "." + fn + " is not a library function");
	});
	return V();
}
V range_v(std::initializer_list<V> se, bool si, bool ei, int line, int col) {
	YS_BRIDGE;
	GUARD(line, col, {
		std::vector<Value> a;
		for (const V &x : se) a.push_back(*vp(x));
		checkRangeBounds(a[0], a[1], a[2], line, col);
		bool isFloat = a[0].type == ValueType::FLOAT || a[1].type == ValueType::FLOAT || a[2].type == ValueType::FLOAT;
		if (a[2].asFloat() == 0) throw ValueError("range step must not be zero", line, col);
		return mk(Value::Range(a[0].asFloat(), a[1].asFloat(), a[2].asFloat(), si, ei, isFloat));
	});
	return V();
}
int v_fwk(const V &v) { // the fixed-width kind (FW_*) of a value, -1 when it is not a fixed-width number
	const Value *x = vp(v);
	if (x->type == ValueType::REFERENCE && x->get_ptr_safe()) x = x->get_ptr_safe();
	return x->type == ValueType::FIXED ? (int)(x->fw & FW_KIND_MASK) : -1;
}
int json_kind(const V &v) {
	switch (V::tag(v)) {
	case 0: return 0;
	case 4: return 1;
	case 1: return 2;
	case 2: return 3;
	case 3: return 4;
	case 5: return 5;
	default: {
		const Value *x = vp(v);
		if (x->type == ValueType::REFERENCE && x->get_ptr_safe()) x = x->get_ptr_safe();
		return x->type == ValueType::LIST ? 6 : x->type == ValueType::DICT ? 7 : -1;
	}
	}
}
bool in_range(const V &item, const V &range) { // the VM's OP_IS_IN on a RangeObject
	const Value &lhs = *vp(item);
	auto *rng = static_cast<RangeObject *>(vp(range)->ref.get());
	if (!lhs.isNumber()) return false;
	double val = lhs.asFloat();
	bool inBounds = (rng->step > 0) ? (val >= rng->start && (rng->endInclusive ? val <= rng->end : val < rng->end))
												 : (val <= rng->start && (rng->endInclusive ? val >= rng->end : val > rng->end));
	if (inBounds && !rng->isFloat && lhs.type == ValueType::INT) return ((int64_t)(val - rng->start) % (int64_t)rng->step == 0);
	return inBounds;
}
RngInfo range_info(const V &range) {
	auto *rng = static_cast<RangeObject *>(vp(range)->ref.get());
	return RngInfo{rng->start, rng->end, rng->step, rng->endInclusive, rng->isFloat};
}
V get_mod(const char *mod, const char *name) {
	YS_BRIDGE;
	GUARD(0, 0, {
		Value m = module_path(mod);
		if (m.type == ValueType::CLASS) {
			auto *cls = static_cast<ClassObject *>(m.ref.get());
			auto it = cls->staticFields.find(name);
			if (it != cls->staticFields.end()) return mk(it->second);
		}
		raise("InternalError", std::string("strict native: ") + mod + "." + name + " is not a library value");
	});
	return V();
}
V binop(int tok, const V &a, const V &b, int line, int col) {
	YS_BRIDGE;
	return mk(valBin(static_cast<TokenType>(tok), *vp(a), *vp(b), line, col));
}

V vm_index(const V &base, const V &idx, int line, int col) {
	YS_BRIDGE;
	GUARD(line, col, return mk(indexValue(*vp(base), *vp(idx), line, col)););
	return V();
}
void vm_store(const V &basev, const V &idx, const V &valv, int line, int col) { // vm.cpp: OP_SET_INDEX on a list or a dict
	YS_BRIDGE;
	GUARD(line, col, {
		const Value &base = deref(basev);
		const Value &val = *vp(valv);
		if (vp(basev)->isConst || base.isConst || base.frozen) throw ConstError("Cannot modify a const value", line, col);
		if (base.type == ValueType::DICT) {
			static_cast<DictObject *>(base.ref.get())->items[*vp(idx)] = val;
			return;
		}
		auto &xs = static_cast<ListObject *>(base.ref.get())->elements;
		long long k = vp(idx)->asInt();
		if (k < 0) k += (long long)xs.size();
		if (k < 0 || k >= (long long)xs.size()) throw IndexError("List assignment index out of range", line, col);
		xs[(size_t)k] = val;
	});
}
V vm_slice(const V &base, const V &lo, const V &hi, const V &step, int line, int col) {
	YS_BRIDGE;
	GUARD(line, col, return mk(indexValue(*vp(base), buildSlice(*vp(lo), *vp(hi), *vp(step), line, col), line, col)););
	return V();
}
bool vm_ord(int mode, const V &a, const V &b) {
	YS_BRIDGE;
	const auto &x = bytesOf(*vp(a)), &y = bytesOf(*vp(b));
	return mode == 0 ? x < y : mode == 1 ? !(y < x) : mode == 2 ? y < x : !(x < y);
}
bool vm_streq(const V &a, const V &b) { YS_BRIDGE; return vp(a)->strictEquals(*vp(b)); }

V enforce_spec(const V &v, const char *spec, int line, int col) {
	YS_BRIDGE;
	static std::map<std::string, std::shared_ptr<TypeSpec>> specs;
	auto &sp = specs[spec];
	if (!sp) sp = parseTypeSpecText(spec);
	Value x = *vp(v);
	GUARD(line, col, { enforceType(x, sp, "the value", line, col); return mk(x); });
	return V();
}
V wide_store(const V &v, std::initializer_list<int> alts) { // a store into `T | bigint`: the VM's enforceType (vm_ops.cpp): the first member the value fits; a fixed-width value is marked so that overflow widens
	YS_BRIDGE;
	Value x = *vp(v);
	if (x.type == ValueType::FIXED) {
		if (!fwIsFloat(x.fw & FW_KIND_MASK)) x.fw |= FW_PROMOTE;
		return mk(x);
	}
	if (x.type == ValueType::INT || x.type == ValueType::BIGINT) {
		for (int a : alts) {
			if (a < 0) return mk(x);
			bool fits = false;
			y_i128 w = 0;
			if (x.type == ValueType::INT) fits = fwFits((uint8_t)a, x.iVal), w = x.iVal;
			else fits = bigToI128(x, w) && fwFits((uint8_t)a, w);
			if (fits) {
				Value r = Value::Fixed((uint8_t)a, (int64_t)(uint64_t)w);
				r.fw |= FW_PROMOTE;
				return mk(r);
			}
		}
	}
	return mk(x);
}
// ------------------------------------------------------------------------------------------------ typed bytes
V bytes_dup(const V &v) { return mk(Value::Bytes(bytesOf(*vp(v)))); }
std::vector<uint8_t> *bytes_vp(const V &v) {
	const Value &x = *vp(v);
	return x.type == ValueType::BYTES ? &bytesOf(x) : nullptr;
}
V bytes_make(std::vector<uint8_t> &&d, std::vector<uint8_t> *&dp) {
	V r = mk(Value::Bytes(std::move(d)));
	dp = &bytesOf(*vp(r));
	return r;
}
V bytes_dup2(const V &v, std::vector<uint8_t> *&dp) {
	const Value &x = *vp(v);
	if (x.type != ValueType::BYTES) { dp = nullptr; return v; } // (a V that is no bytes: the copy of the V itself, as before)
	V r = mk(Value::Bytes(bytesOf(x)));
	dp = &bytesOf(*vp(r));
	return r;
}
[[noreturn]] void bytes_fail_at(const V &b, int64_t i, int line, int col) {
	(void)vm_index(b, V::of(i), line, col); // raises the VM's IndexError
	raise("InternalError", "strict native: a bytes index that should have failed did not", line, col);
}
[[noreturn]] void bytes_fail_put(V &b, int64_t i, int64_t x, int line, int col) {
	bytes_store(b, V::of(i), V::of(x), line, col); // raises the VM's IndexError / OverflowError
	raise("InternalError", "strict native: a bytes store that should have failed did not", line, col);
}
[[noreturn]] void bytes_fail_push(V &b, int64_t x, int line, int col) {
	(void)call_method(b, "append", {V::of(x)}, line, col);
	raise("InternalError", "strict native: a bytes append that should have failed did not", line, col);
}
[[noreturn]] void bytes_fail_null(const V &b) {
	(void)call_func("length", {b}, 0, 0);
	raise("InternalError", "strict native: a bytes value was used before it was made");
}
int64_t bytes_len(const V &b) { return (int64_t)bytesOf(*vp(b)).size(); }
V bytes_at(const V &b, int64_t i) { return mk(Value::Fixed(FW_U8, bytesOf(*vp(b))[i])); }
bool bytes_truthy(const V &b) { return !bytesOf(*vp(b)).empty(); }
bool bytes_has(const V &x, const V &b) { return bytesHas(*vp(b), *vp(x)); }
void bytes_store(V &bv, const V &idxv, const V &valv, int line, int col) { // vm.cpp: OP_SET_INDEX on a bytes
	YS_BRIDGE;
	GUARD(line, col, {
		auto &d = bytesOf(*vp(bv));
		const Value &index = *vp(idxv), &val = *vp(valv);
		if (!index.isNumber() || index.type == ValueType::FLOAT || index.type == ValueType::BOOL) throw TypeError("Bytes index must be a number", line, col);
		int64_t idx = index.asInt();
		if (idx < 0) idx += d.size();
		if (idx < 0 || idx >= (int64_t)d.size()) throw IndexError("Bytes assignment index out of range", line, col);
		try { d[idx] = bytesElemOf(val); } catch (LangError &e) { if (e.line == 0) e.line = line, e.col = col; throw; }
	});
}
void bytes_slice_store(V &bv, const V &lo, const V &hi, const V &step, const V &valv, int line, int col) {
	YS_BRIDGE;
	GUARD(line, col, {
		auto &d = bytesOf(*vp(bv));
		const Value &val = *vp(valv);
		Value sl = buildSlice(*vp(lo), *vp(hi), *vp(step), line, col);
		auto *so = static_cast<SliceObject *>(sl.ref.get());
		if (so->step.type == ValueType::INT && so->step.asInt() != 1) throw ValueError("Slice assignment does not support a step", line, col);
		if (val.type != ValueType::BYTES && val.type != ValueType::LIST && val.type != ValueType::TUPLE) throw TypeError("Slice assignment needs a bytes, list or tuple", line, col);
		std::vector<uint8_t> repl;
		try { repl = bytesFromIterable(val); } catch (LangError &e) { if (e.line == 0) e.line = line, e.col = col; throw; }
		int64_t len = (int64_t)d.size();
		int64_t a = so->start.type == ValueType::INT ? so->start.asInt() : 0;
		int64_t b = so->end.type == ValueType::INT ? so->end.asInt() : len;
		if (a < 0) a += len;
		if (b < 0) b += len;
		a = std::max(int64_t(0), std::min(a, len));
		b = std::max(a, std::min(b, len));
		d.erase(d.begin() + a, d.begin() + b);
		d.insert(d.begin() + a, repl.begin(), repl.end());
	});
}

// ------------------------------------------------------------------------------------------------ vectors (LT3)
V xfer_v(const V &x) {
	YS_BRIDGE;
	GUARD(0, 0, return mk(concTransferOut(*vp(x)));)
	return V();
}
V vec_dup(const V &v) { return mk(shallowCopy(*vp(v))); }
Vec vec_new(const std::vector<V> &elems) {
	YS_BRIDGE;
	std::vector<Value> e;
	e.reserve(elems.size());
	for (const V &x : elems) e.push_back(*vp(x));
	return Vec(mk(Value::Vector(e)));
}
static VectorObject *vo(const V &v) { return static_cast<VectorObject *>(vp(v)->ref.get()); }
int64_t vec_len(const Vec &v) { return (int64_t)vo(v.v)->elements.size(); }
V vec_at(const Vec &v, int64_t idx, int line, int col) { // vm_ops.cpp: the index of a vector
	YS_BRIDGE;
	auto &el = vo(v.v)->elements;
	if (idx < 0) idx += (int64_t)el.size();
	if (idx < 0 || idx >= (int64_t)el.size()) GUARD(line, col, { throw IndexError("Vector index out of range", line, col); });
	return mk(el[idx]);
}
void vec_set(Vec &v, int64_t idx, const V &x, int line, int col) { // vm.cpp: an item assignment (the static element type of the program fits x already)
	YS_BRIDGE;
	auto &el = vo(v.v)->elements;
	if (idx < 0) idx += (int64_t)el.size();
	if (idx < 0 || idx >= (int64_t)el.size()) GUARD(line, col, { throw IndexError("Vector assignment index out of range", line, col); });
	el[idx] = *vp(x);
}
int64_t vec_geti(const Vec &v, int64_t i, int line, int col) {
	V x = vec_at(v, i, line, col);
	const Value &e = *vp(x);
	if (e.type != ValueType::INT) raise("TypeError", "internal: a vector element that is not a 64-bit int was read as one", line, col);
	return e.iVal;
}
double vec_getf(const Vec &v, int64_t i, int line, int col) {
	V x = vec_at(v, i, line, col);
	const Value &e = *vp(x);
	if (e.type != ValueType::FLOAT) raise("TypeError", "internal: a vector element that is not a float was read as one", line, col);
	return e.fVal;
}
int64_t vec_small(I x, int line, int col) {
	if (x.b) { big_free(x.b); raise("TypeError", "internal: an int that left 64 bits was stored into a vector", line, col); }
	return x.v;
}
bool vec_ord(int mode, const V &a, const V &b, int line, int col) {
	YS_BRIDGE;
	GUARD(line, col, {
		const Value &x = *vp(a), &y = *vp(b);
		requireOrderable(x, y, line, col);
		Boot &bt = boot();
		auto less = [&](const Value &p, const Value &q) { return orderLess(p, q, bt.interp.env, bt.vm->methodResolver, bt.vm->importResolver); };
		return mode == 0 ? less(x, y) : mode == 1 ? !less(y, x) : mode == 2 ? less(y, x) : !less(x, y);
	});
	return false;
}
V tl_new(const std::vector<V> &elems, bool isConst) {
	YS_BRIDGE;
	std::vector<Value> e;
	e.reserve(elems.size());
	for (const V &x : elems) e.push_back(*vp(x));
	Value t = Value::Tuple(e);
	t.isConst = isConst;
	return mk(t);
}
V tl_copy(const V &t) { // `let u := t`: a new tuple (its elements are const: Value::Tuple marks them)
	YS_BRIDGE;
	Value r = shallowCopy(*vp(t));
	r.isConst = false;
	r.isLocked = false;
	return mk(r);
}
V tl_deep(const V &t) {
	YS_BRIDGE;
	CloneDunderScope keepFlags; // OP_DEEP_COPY: the elements of a `$` copy keep the flags of their own copies (not const)
	Value r = deepCopy(*vp(t));
	r.isConst = false;
	r.isLocked = false;
	return mk(r);
}
void tl_sync(const V &t, int64_t i, const V &list) {
	YS_BRIDGE;
	auto &el = static_cast<TupleObject *>(vp(t)->ref.get())->elements;
	static_cast<ListObject *>(el[(size_t)i].ref.get())->elements = static_cast<ListObject *>(vp(list)->ref.get())->elements;
}
V tl_at(const V &t, int64_t i, int line, int col) {
	YS_BRIDGE;
	const Value &tv = *vp(t);
	auto &el = static_cast<TupleObject *>(tv.ref.get())->elements;
	if (i < 0 || i >= (int64_t)el.size()) raise("IndexError", "Tuple index out of range", line, col);
	Value e = el[i];
	if (tv.isConst) e.isConst = true; // an element of a const value is const
	return mk(e);
}
V tl_call(const V &t, int64_t i, const char *name, std::initializer_list<V> args, int line, int col) {
	YS_BRIDGE;
	V e = tl_at(t, i, line, col);
	return call_method(e, name, args, line, col);
}
bool tl_has(const V &x, const V &t) { // OP_IS_IN on a tuple
	YS_BRIDGE;
	const Value &lhs = *vp(x);
	for (const auto &item : static_cast<TupleObject *>(vp(t)->ref.get())->elements)
		if (item.strictEquals(lhs)) return true;
	return false;
}
bool vec_has(const V &x, const Vec &v) { // OP_IS_IN on a vector
	YS_BRIDGE;
	const Value &lhs = *vp(x);
	for (const auto &item : vo(v.v)->elements)
		if (item.strictEquals(lhs)) return true;
	return false;
}
V vec_vcall(int tok, const V &a, const V &b, int line, int col) {
	YS_BRIDGE;
	GUARD(line, col, {
		Value r = valBin(static_cast<TokenType>(tok), *vp(a), *vp(b), line, col);
		if (r.type == ValueType::VECTOR)
			for (const Value &e : static_cast<VectorObject *>(r.ref.get())->elements)
				if (e.type == ValueType::BIGINT) raise("TypeError", "internal: a vector element left 64 bits", line, col);
		return mk(r);
	});
	return V();
}

bool ucmp_v(int tok, const V &a, const V &b, int line, int col) { return as_b(binop(tok, a, b, line, col)); }

// ------------------------------------------------------------------------------------------------ destructors
// The registries are per worker (docs/concurrency-workers.md, "Destructors and the collector"): an object never leaves the worker that made it (values cross between tasks only by the
// transfer rules), so a registry is touched by its own thread; its mutex is taken on every access all the same (an object freed on another thread, the end-of-program sweep over the
// sets of workers that have ended), uncontended it costs one atomic. Sequence numbers are per worker (a shared counter bounced its cache line between the workers) with the worker's index in the low bits, so "newest first" holds exactly inside a worker. A set outlives its thread (never freed):
// it is marked `dead` when the thread ends and `run_exit_destructors` of the root visits the dead ones.
struct RegSet {
	std::mutex mu;
	DReg *newest = nullptr; // the live objects, linked from the newest to the oldest
	std::atomic<bool> dead{false};
	uint64_t seq = 0; // creation counter of this worker; a sequence number is (counter << 8 | the worker's index): in one worker exactly creation order, across workers an interleaving by age
	unsigned idx = 0;
};
static std::mutex g_setsMu;
static std::vector<RegSet *> &allSets() { static std::vector<RegSet *> *v = new std::vector<RegSet *>(); return *v; }
struct TlReg {
	RegSet *s;
	TlReg() : s(new RegSet) { std::lock_guard<std::mutex> lk(g_setsMu); s->idx = (unsigned)(allSets().size() & 0xff); allSets().push_back(s); }
	~TlReg() { s->dead.store(true); }
};
static RegSet &mine() { static thread_local TlReg t; return *t.s; }
DReg::DReg() {
	RegSet &r = mine();
	own = &r;
	std::lock_guard<std::mutex> lk(r.mu);
	dseq = (++r.seq << 8) | r.idx;
	if ((older = r.newest)) older->newer = this;
	r.newest = this;
}
DReg::DReg(const DReg &) : DReg() {}
DReg::~DReg() {
	RegSet &r = *static_cast<RegSet *>(own);
	std::lock_guard<std::mutex> lk(r.mu);
	(newer ? newer->older : r.newest) = older;
	if (older) older->newer = newer;
}
// the sets this thread may sweep: its own and those of ended threads
static std::vector<RegSet *> sweepable() {
	std::vector<RegSet *> r{&mine()};
	std::lock_guard<std::mutex> lk(g_setsMu);
	for (RegSet *s : allSets()) if (s != r[0] && s->dead.load()) r.push_back(s);
	return r;
}
static bool have_dregs() {
	for (RegSet *s : sweepable()) { std::lock_guard<std::mutex> lk(s->mu); if (s->newest) return true; }
	return false;
}
void release_kids(std::vector<KidRel> k) {
	std::stable_sort(k.begin(), k.end(), [](const KidRel &a, const KidRel &b) { return a.seq > b.seq; });
	for (auto &x : k) x.f();
}
static void sweep_if_uncaught(const Error &e) {
	if (small_stack) return; // in a task: its joiner gets the error (a detached one reports it) and the program goes on
	if (!have_dregs()) return;
	for (auto *regs : try_regs)
		for (const char *n : *regs)
			if (!*n || e.is(n)) return; // (an empty name: a __destruct__, DtorRun)
	run_exit_destructors();
}
static void native_exit_destructors() {
	for (int round = 0; round < 100; round++) { // a destructor may create more objects with a destructor: they get their turn too
		std::vector<std::pair<uint64_t, op<Obj>>> live;
		for (RegSet *rs : sweepable()) {
			std::vector<std::pair<uint64_t, DReg *>> snap;
			{ std::lock_guard<std::mutex> lk(rs->mu); for (DReg *d = rs->newest; d; d = d->older) snap.emplace_back(d->dseq, d); }
			for (auto &kv : snap)
				if (!kv.second->ddead)
					if (kv.second->ys_dobj()->rc - 1 < (1ull << 62) - 1) live.emplace_back(kv.first, op<Obj>(kv.second->ys_dobj()));
		}
		if (live.empty()) return;
		std::sort(live.begin(), live.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
		std::set<const Obj *> owned;
		for (auto &e : live) {
			std::vector<op<Obj>> kids;
			dynamic_cast<DReg *>(e.second.get())->ys_dkids(kids);
			for (auto &k : kids) owned.insert(k.get());
		}
		std::function<void(const op<Obj> &)> destroy = [&](const op<Obj> &o) {
			DReg *d = dynamic_cast<DReg *>(o.get());
			if (!d || d->ddead) return;
			d->ys_run_dtor();
			std::vector<op<Obj>> kids;
			d->ys_dkids(kids);
			std::vector<std::pair<uint64_t, op<Obj>>> ks;
			for (auto &k : kids) if (auto *kd = dynamic_cast<DReg *>(k.get())) if (!kd->ddead) ks.emplace_back(kd->dseq, k);
			std::sort(ks.begin(), ks.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
			for (auto &k : ks) destroy(k.second);
		};
		for (auto &e : live) if (!owned.count(e.second.get())) destroy(e.second);
		for (auto &e : live) destroy(e.second); // anything left (a cycle of holders): newest first
	}
}
void run_exit_destructors() { // the native objects, then the VM's own survivors (objects of a library: their __destruct__ runs through the VM)
	native_exit_destructors();
	::runExitDestructors();
}
void sweep_ended_workers() { if (have_dregs()) native_exit_destructors(); }
// ------------------------------------------------------------------------------------------------ the program
i64 exit_code(I x, int line, int col) {
	if (!x.b) return x.v;
	raise("ValueError", "exit() status must be between 0 and 255, got " + slow_str(x), line, col);
}
void exit_program(i64 code, int line, int col) {
	if (code < 0 || code > 255) raise("ValueError", "exit() status must be between 0 and 255, got " + std::to_string(code), line, col);
	run_exit_destructors();
	std::cout.flush();
	fflush(nullptr);
	_exit((int)code);
}
void sys_exit(i64 code, int line, int col) {
	if (code < 0 || code > 255) raise("ValueError", "System.Exit() status must be between 0 and 255, got " + std::to_string(code), line, col);
	exit_program(code, line, col);
}
// an error inside __destruct__: the VM shows it as a Warning and goes on (vm_ops.cpp runDestructor)
static YS_TLS std::unique_ptr<Error> gPendErr; // belongs to g_pend, which is per thread too
const std::vector<const char *> &dtor_tries = *new const std::vector<const char *>{""}; // never destroyed: objects may still be closed while the program ends
void (*dtor_hook)(bool) = nullptr;
Error *pend_swap(Error *e) {
	Error *was = gPendErr.release();
	gPendErr.reset(e);
	g_pend = e != nullptr;
	return was;
}
void dtor_failed(const char *cls, const Error &e) {
	const LangError &l = le(e);
	LangError w("Warning", std::string("__destruct__ of ") + cls + " failed: " + l.type + ": " + l.message, -7000000, l.line, l.col);
	w.file = l.file;
	// a `catch Warning` is waiting: the VM raises it at its next safe point (the end of the try, a return); only the first one waits
	Error we = wrap(w);
	for (auto *regs : try_regs)
		for (const char *n : *regs)
			if (we.is(n)) { if (!gPendErr) { gPendErr.reset(new Error(we)); g_pend = true; } return; }
	std::cout.flush();
	fflush(stdout);
	renderDiagnostic(std::cerr, toDiagnostic(w, true), "", gScript);
}
void pend_raise() {
	g_pend = false;
	std::unique_ptr<Error> e = std::move(gPendErr);
	if (!e) return;
	for (auto *regs : try_regs)
		for (const char *n : *regs)
			if (e->is(n)) throw *e;
	std::cout.flush();
	renderDiagnostic(std::cerr, toDiagnostic(le(*e), true), "", gScript);
}
static int reportUncaught(const Error &e) {
	std::cout.flush();
	fflush(stdout);
	const LangError &l = le(e);
	renderDiagnostic(std::cerr, toDiagnostic(l, true), "", gScript);
	std::cerr << "Program crashed: error code " << l.code << ", process exit status 1\n";
	return 1;
}
struct MainArgs {
	void (*body)();
	int rc;
};
static int runBody(void (*body)(), size_t room) {
	char probe;
	stack_floor = reinterpret_cast<char *>(reinterpret_cast<std::uintptr_t>(&probe) - room); // an address far below this frame, not an element of probe
	frames_left = (int)max_depth - 1;
	int rc = 0;
	try {
		body();
	} catch (const Error &e) {
		rc = reportUncaught(e);
	} catch (const LangError &e) {
		rc = reportUncaught(wrap(e));
	}
	fflush(stdout);
	return rc;
}
#if !defined(_WIN32)
static void *mainThread(void *p) {
	auto *a = static_cast<MainArgs *>(p);
	a->rc = runBody(a->body, ((size_t)1 << 30) - ((size_t)8 << 20));
	return nullptr;
}
// The body runs on a big stack of its own WITHOUT a second thread: a process that never starts a thread keeps libstdc++'s shared_ptr
// reference counts non-atomic (__libc_single_threaded), which is most of the cost of an object call. A program that starts a thread
// later (a library) flips the flag and the counts become atomic again by themselves.
static ucontext_t gMainCtx, gBodyCtx;
static MainArgs *gArgs;
static void bodyEntry() { gArgs->rc = runBody(gArgs->body, ((size_t)1 << 30) - ((size_t)8 << 20)); }
#endif
int run_main(const char *script, void (*body)()) {
	g_vmGcOff = true; // D210: a native program has no VM roots: a Value held in native code (a library object, a Server) must not be finalised by the VM collector while it is in use
	tuneAllocator();
	enableColors();
	ylt::fail_hook = [](const char *type, const std::string &msg, int line, int col) { raise(type, msg, line, col); };
	gScript = script;
	// ruling 5 (2026-12-14): System.Args() is [script, words...]; a native program has no script, so the script is the name the source had when it was transpiled
	g_scriptArgs.assign({"ymm", script});
	for (int i = 1; i < g_argc; i++) g_scriptArgs.push_back(g_argv[i]);
	MainArgs a{body, 1};
#if !defined(_WIN32)
	const size_t sz = (size_t)1 << 30;
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif
#ifndef MAP_STACK
#define MAP_STACK 0 // not on macOS/BSD
#endif
	void *stk = mmap(nullptr, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK, -1, 0);
	if (!getenv("YS_THREAD_MAIN") && stk != MAP_FAILED && getcontext(&gBodyCtx) == 0) {
		gBodyCtx.uc_stack.ss_sp = stk;
		gBodyCtx.uc_stack.ss_size = sz;
		gBodyCtx.uc_link = &gMainCtx;
		gArgs = &a;
		makecontext(&gBodyCtx, bodyEntry, 0);
		if (swapcontext(&gMainCtx, &gBodyCtx) == 0) return a.rc;
	}
	pthread_attr_t attr;
	pthread_t th;
	if (pthread_attr_init(&attr) == 0 && pthread_attr_setstacksize(&attr, (size_t)1 << 30) == 0 && pthread_create(&th, &attr, mainThread, &a) == 0) {
		pthread_join(th, nullptr);
		return a.rc;
	}
#endif
	{ // no big stack: the process stack (the limit is the one the system gave)
		size_t room = (size_t)8 << 20;
#if !defined(_WIN32)
		struct rlimit rl;
		if (getrlimit(RLIMIT_STACK, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY) room = (size_t)rl.rlim_cur;
#endif
		return runBody(body, room > ((size_t)2 << 20) ? room - ((size_t)1 << 20) : room / 2);
	}
}
// ---- N9 (report D206): built-in conversions and formatting without the bridge. The VM's own functions run on plain values (no interpreter state, so no lock): the text
// rules of int(str) / float(str) are include/ylang/conv_parse.hpp, the format specs and round are the VM's applyFormatSpec / roundHalfAway (stdlib/builtins.cpp, ext.cpp).
} // namespace ys
std::string applyFormatSpec(const Value &v, const std::string &spec, int l, int c);
Value roundHalfAway(double v, long long digits, bool given, int l, int c);
namespace ys {
I bi_int_str(const std::string &s, int line, int col) {
	long long v; // the VM's int64 is `long long`: the border
	int r = ycv::parse_int(s, v);
	if (r == 1) return I{(i64)v, nullptr};
	if (r == 0) raise("ValueError", "Invalid literal for int(): '" + s + "'", line, col);
	return as_I(call_func("int", {V::of(s)}, line, col)); // beyond 64 bits: the VM builds the BigInt
}
I bigint_str(const std::string &s, int line, int col) {
	i64 v = 0;
	size_t i = 0;
	if (s.size() <= 18)
		for (; i < s.size() && s[i] >= '0' && s[i] <= '9'; i++) v = v * 10 + (s[i] - '0');
	if (i == s.size() && i >= 1) return I{v, nullptr}; // (the bigint(n) of an int that fits is that int)
	return as_I(call_func("bigint", {V::of(s)}, line, col));
}
I bi_int_grp(const ylt::RxM &m, long long k, int il, int ic, int line, int col) {
	const long long j = m.idx(k);
	if (j < 0) raise_index(il, ic);
	if (!m.spill) {
		const char *p = m.base + m.ov[2 * j];
		const size_t n = m.ov[2 * j + 1] - m.ov[2 * j];
		i64 v = 0;
		size_t i = 0;
		if (n <= 18)
			for (; i < n && p[i] >= '0' && p[i] <= '9'; i++) v = v * 10 + (p[i] - '0');
		if (n >= 1 && i == n) return I{v, nullptr};
	}
	return bi_int_str(m.at(k, il, ic), line, col);
}
double bi_float_str(const std::string &s, int line, int col) {
	double d;
	if (!ycv::parse_float(s, d)) raise("ValueError", "Could not convert string to float: '" + s + "'", line, col);
	return d;
}
std::string bi_fmt_i(i64 n, const std::string &spec, int line, int col) { GUARD(line, col, return applyFormatSpec(Value::Int(n), spec, line, col);) }
std::string bi_fmt_f(double d, const std::string &spec, int line, int col) { GUARD(line, col, return applyFormatSpec(Value::Float(d), spec, line, col);) }
std::string bi_fmt_s(const std::string &s, const std::string &spec, int line, int col) { GUARD(line, col, return applyFormatSpec(Value::String(s), spec, line, col);) }
std::string bi_fmt_b(bool b, const std::string &spec, int line, int col) { GUARD(line, col, return applyFormatSpec(Value::Bool(b), spec, line, col);) }
I bi_round_i(double d, int line, int col) { // round(x): an int whatever the size
	GUARD(line, col, Value r = roundHalfAway(d, 0, false, line, col); if (r.type == ValueType::INT) return I{r.iVal, nullptr}; return fromValue(r);)
}
I bi_floor(double d, int mode, const char *name, int line, int col) { // Math.Floor / Ceil / Trunc of a float (math.cpp, ext.cpp): an int, a BigInt beyond 64 bits
	double v = mode == 0 ? std::floor(d) : mode == 1 ? std::ceil(d) : std::trunc(d);
	if (!std::isfinite(v)) raise("ValueError", std::string("Math.") + name + "() needs a finite number", line, col);
	if (std::fabs(v) < 9.2e18) return I{(i64)v, nullptr};
	GUARD(line, col, return fromValue(floorToInt(v));)
}
double bi_round_f(double d, i64 digits, int line, int col) { // round(x, digits) with digits >= 0
	GUARD(line, col, return roundHalfAway(d, digits, true, line, col).fVal;)
}
} // namespace ys

namespace ys {
void ovf_bin2(int op, i64 a, i64 b, const OvfSite *s) { ovf_bin(op, a, b, s->sink, s->name, s->line, s->col); }
void ovf_bin(int op, i64 a, i64 b, int sink, const char *name, int line, int col) { raise_big(slow_bin(op, mk(a), mk(b), 0, 0).b, sink, name, line, col); }
}

// ---------------------------------------------------------------------------------------------------- FFI (docs/ffi.md)
#include "ylang/ffi.hpp"
#include "ylang/bytes_kit.hpp"
namespace ys {
namespace ffi_rt {
static std::vector<std::string> libList(std::initializer_list<const char *> libs) {
	std::vector<std::string> v;
	for (const char *l : libs) v.push_back(l);
	return v;
}
void *resolve(std::initializer_list<const char *> libs, const char *symbol, int l, int c) {
	void *p = nullptr;
	std::string et, em;
	if (!::ffi::resolveSymbol(libList(libs), symbol, &p, et, em)) raise(et.c_str(), em, l, c);
	return p;
}
void *free_fn(std::initializer_list<const char *> libs, const char *name, int l, int c) {
	void *p = ::ffi::freeFunction(libList(libs), name);
	if (!p) raise("ImportError", std::string("extern: the free function '") + name + "' for an owned_str result was not found", l, c);
	return p;
}
void nul(const char *fn, const char *param, int l, int c) { raise("ValueError", ::ffi::msgNul(fn, param), l, c); }
static std::string checked(const char *p, const char *fn, int l, int c) {
	size_t n = std::strlen(p);
	std::vector<uint8_t> d((const uint8_t *)p, (const uint8_t *)p + n);
	int64_t bad = bytesBadUtf8(d);
	if (bad >= 0) raise("ValueError", ::ffi::msgBadUtf8(fn, bad), l, c);
	return std::string(p, n);
}
std::string str_result(const char *p, const char *fn, const char *typeText, int l, int c) {
	if (!p) raise("ValueError", ::ffi::msgNullResult(fn, typeText), l, c);
	return checked(p, fn, l, c);
}
std::optional<std::string> str_opt(const char *p, const char *fn, int l, int c) {
	if (!p) return std::nullopt;
	return checked(p, fn, l, c);
}
std::string owned_result(char *p, void *freeFn, const char *fn, const char *typeText, int l, int c) {
	if (!p) raise("ValueError", ::ffi::msgNullResult(fn, typeText), l, c);
	try {
		std::string r = checked(p, fn, l, c);
		((void (*)(void *))freeFn)(p);
		return r;
	} catch (...) {
		((void (*)(void *))freeFn)(p);
		throw;
	}
}
std::optional<std::string> owned_opt(char *p, void *freeFn, const char *fn, int l, int c) {
	if (!p) return std::nullopt;
	return owned_result(p, freeFn, fn, "", l, c);
}
std::atomic<bool> g_nested{false};
int (*thread_ident)(std::string &name) = nullptr;
static std::mutex g_openMu;
static std::map<uint64_t, std::map<int, std::string>> g_opened; // declaration -> the threads whose block bound it (0: outside any thread)
static int identity(std::string &name) {
	if (thread_ident) return thread_ident(name);
	name = "main";
	return 0;
}
void opened(uint64_t decl) {
	std::string nm;
	int id = identity(nm);
	std::lock_guard<std::mutex> lk(g_openMu);
	g_opened[decl][id] = nm;
	g_nested.store(true, std::memory_order_relaxed);
}
void opened_top(uint64_t decl) {
	std::lock_guard<std::mutex> lk(g_openMu);
	g_opened[decl][0] = "main";
}
void check_thread_slow(uint64_t decl, const char *fn, int l, int c) {
	std::string nm;
	int id = identity(nm);
	std::string who;
	{
		std::lock_guard<std::mutex> lk(g_openMu);
		auto it = g_opened.find(decl);
		if (it == g_opened.end() || it->second.count(0) || it->second.count(id)) return;
		for (auto &kv : it->second) who += (who.empty() ? "" : " and ") + kv.second;
		if (it->second.size() == 1) who += "";
		std::string msg = std::string("extern ") + fn + "() was opened in " + who + " and is pinned to " + (it->second.size() == 1 ? "it" : "them") + "; it was called from " + nm;
		raise("ThreadAffinityError", msg, l, c);
	}
}
void errno_pre() {
#ifdef _WIN32
	SetLastError(0);
#endif
	errno = 0;
}
void errno_post() {
#ifdef _WIN32
	::ffi::setErrno((int)GetLastError());
#else
	::ffi::setErrno(errno);
#endif
}
} // namespace ffi_rt
} // namespace ys
