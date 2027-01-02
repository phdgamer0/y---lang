#include "ylang/vm.hpp"
#include "ylang/conc.hpp"
#include "ylang/fixed.hpp"
static inline bool isNanValue(const Value &v) { return (v.type == ValueType::FLOAT || (v.type == ValueType::FIXED && (v.fw & 0x0F) >= 9)) && std::isnan(v.fVal); }
#include "ylang/strict_check.hpp"
#include "ylang/strict_sigs.hpp"
#include "ylang/diagnostics.hpp"
#include "objects.hpp"
#include "types.hpp"
#include "installed_ymm.hpp"
#include "ylang/diagnostics.hpp"
#include <cstdlib>
#include <unistd.h>

#ifdef _WIN32
#include <shellapi.h>
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#if defined(__GLIBCXX__) && defined(__x86_64__) && !defined(_GLIBCXX_DEBUG)
// native libraries make VM objects of their own: another size breaks every installed one
static_assert(sizeof(VM) == 432, "the layout of VM changed: bump YLANG_ABI_VERSION (include/ylang/abi.hpp), rebuild the libraries, then update this number");
#endif

// const seen through a reference too: `@const x`, a const variable, or a reference into a const value
static bool isConstView(const Value &v) {
	if (v.isConst || v.frozen)
		return true;
	if (v.type == ValueType::REFERENCE) {
		Value *t = v.get_ptr_safe();
		return t && (t->isConst || t->frozen);
	}
	return false;
}

// 2026-12-27 ruling: an object that comes out of a const container or carries the const mark itself keeps it when a loop variable or an unpacked name is bound
// (the name is rebindable, the object stays const: `frozen`, like `let acc = constParam`)
// (a tuple marks all its elements const: there only `frozen` tells that the object was const before)
static inline bool constInstance(const Value &v, bool containerConst, bool inTuple = false) {
	return v.type == ValueType::INSTANCE && (containerConst || v.frozen || (v.isConst && !inTuple));
}
// an element taken out of a tuple into a list: the tuple's own const mark goes, the object's stays (as `frozen`)
static inline Value untupled(const Value &e) {
	if (e.type != ValueType::INSTANCE || !e.isConst)
		return e;
	Value r = e;
	r.isConst = false;
	return r;
}

// a value as it would be written in source: strings in quotes, also inside collections
static std::string replRepr(const Value &v) {
	NestGuard nestGuard;
	auto join = [](const std::vector<Value> &items) {
		std::string s;
		for (size_t i = 0; i < items.size(); i++)
			s += (i ? ", " : "") + replRepr(items[i]);
		return s;
	};
	auto &active = taskCtx().replActive; // a list that holds itself echoes <self>
	struct Release {
		const HeapObject *k;
		~Release() { if (k) taskCtx().replActive.erase(k); }
	} release{nullptr};
	if (v.ref && (v.type == ValueType::LIST || v.type == ValueType::TUPLE)) {
		if (!active.insert(v.ref.get()).second)
			return "<self>";
		release.k = v.ref.get();
	}
	switch (v.type) {
	case ValueType::STRING: return "\"" + v.asString() + "\"";
	case ValueType::LIST: return "[" + join(static_cast<ListObject *>(v.ref.get())->elements) + "]";
	case ValueType::TUPLE: {
		auto &e = static_cast<TupleObject *>(v.ref.get())->elements;
		return e.empty() ? "()" : "(" + join(e) + (e.size() == 1 ? ",)" : ")");
	}
	default: return valueToString(v);
	}
}

bool isMethodName(const string &name); // methods.cpp
string removedFileName(const string &name); // stdlib/filestream.cpp: the snake_case name that replaced a PascalCase FileStream / file name, or ""

// AttributeError with a "did you mean" over the fields and methods the object does have
// `m.helper` where helper is a `#private:` name of the module m: say so instead of "no attribute"
static void checkPrivateModuleMember(const Value &obj, const string &name, int line, int col) {
	if (obj.type != ValueType::DICT || !static_cast<DictObject *>(obj.ref.get())->isModule)
		return;
	auto env = static_cast<DictObject *>(obj.ref.get())->moduleEnv.lock();
	if (!env)
		return;
	for (auto &m : loadedModules)
		if (m->env == env && m->privateNames.count(name))
			throw ModuleError("'" + name + "' is private in the module '" + std::filesystem::path(m->file).filename().string() + "'", line, col)
				.help("a name under `#private:` is for the module's own code; use a public name, or move '" + name + "' above `#private:` in the module");
}

static LangError noAttribute(const string &what, const string &name, ClassObject *cls, InstanceObject *inst, int line, int col) {
	std::vector<string> names;
	if (inst)
		for (auto &kv : inst->fields)
			names.push_back(kv.first);
	for (auto *c : cls->mro) {
		for (auto &kv : c->methods)
			names.push_back(kv.first);
		for (auto &kv : c->staticFields)
			names.push_back(kv.first);
	}
	LangError err = AttributeError(what + " has no attribute '" + name + "'", line, col);
	string guess = closestMatch(name, names);
	string renamed = cls->name == "FileStream" ? removedFileName(name) : "";
	if (!renamed.empty())
		err.help("'" + name + "' was renamed '" + renamed + "'");
	else if (!guess.empty())
		err.help("did you mean '" + guess + "'?");
	return err;
}

// a container constant (folded literal, comprehension, default) must be a fresh object on every load
static Value freshConstant(const Value &c) {
	switch (c.type) {
	case ValueType::LIST: case ValueType::DICT: case ValueType::SET:
	case ValueType::TUPLE: case ValueType::VECTOR: case ValueType::BYTES:
		return deepCopy(c);
	default:
		return c;
	}
}


// ---- fused (quickened) instructions: int/float fast paths; false means "take the plain instruction sequence" ----
struct QRes {
	ValueType type;
	union {
		long long i;
		double f;
		bool b;
	};
};
// forced: it sits on the path of every fused arithmetic/compare instruction, and the compiler left it as a call
#if defined(__GNUC__) || defined(__clang__)
#define YLANG_FORCE_INLINE __attribute__((always_inline))
#else
#define YLANG_FORCE_INLINE
#endif
[[maybe_unused]] YLANG_FORCE_INLINE static inline bool quickBin(uint8_t op, const Value &a, const Value &b, QRes &r) {
	if (a.type == ValueType::INT && b.type == ValueType::INT) {
		const long long x = a.iVal, y = b.iVal;
		long long res;
		r.type = ValueType::INT;
		switch ((OpCode)op) {
		case OpCode::OP_ADD:
			if (__builtin_add_overflow(x, y, &res)) return false;
			r.i = res; return true;
		case OpCode::OP_SUB:
			if (__builtin_sub_overflow(x, y, &res)) return false;
			r.i = res; return true;
		case OpCode::OP_MUL:
			if (__builtin_mul_overflow(x, y, &res)) return false;
			r.i = res; return true;
		case OpCode::OP_MOD: {
			if (y == 0 || y == -1) return false;
			if (x >= 0 && y > 0 && ((unsigned long long)(x | y) >> 32) == 0) { // 32-bit division is several times faster than idiv r64
				r.i = (long long)((uint32_t)x % (uint32_t)y);
				return true;
			}
			long long m = x % y;
			r.i = (m != 0 && ((m ^ y) < 0)) ? m + y : m; // floored, like OP_MOD
			return true;
		}
		default: break;
		}
		r.type = ValueType::BOOL;
		switch ((OpCode)op) {
		case OpCode::OP_LT: r.b = x < y; return true;
		case OpCode::OP_LTE: r.b = x <= y; return true;
		case OpCode::OP_GT: r.b = x > y; return true;
		case OpCode::OP_GTE: r.b = x >= y; return true;
		case OpCode::OP_STRICT_EQ: r.b = x == y; return true;
		case OpCode::OP_STRICT_NEQ: r.b = !(x == y); return true;
		default: return false;
		}
	}
	if (a.type == ValueType::FLOAT && b.type == ValueType::FLOAT) {
		const double x = a.fVal, y = b.fVal;
		r.type = ValueType::FLOAT;
		switch ((OpCode)op) {
		case OpCode::OP_ADD: r.f = x + y; return true;
		case OpCode::OP_SUB: r.f = x - y; return true;
		case OpCode::OP_MUL: r.f = x * y; return true;
		default: break;
		}
		r.type = ValueType::BOOL;
		switch ((OpCode)op) {
		case OpCode::OP_LT: r.b = x < y; return true;
		case OpCode::OP_LTE: r.b = x <= y; return true;
		case OpCode::OP_GT: r.b = x > y; return true;
		case OpCode::OP_GTE: r.b = x >= y; return true;
		case OpCode::OP_STRICT_EQ: r.b = x == y; return true;
		case OpCode::OP_STRICT_NEQ: r.b = !(x == y); return true;
		default: return false;
		}
	}
	return false;
}
void quickenChunk(Chunk &c); // vm_ops.cpp

// a field has a string of its own, never the program's literal, so `r.name.upper()` changes the field after `self.name = "ab"` too; a string that only the field holds takes the text without an allocation
static inline void storeField(Value &slot, Value &&val) {
	if (val.type == ValueType::STRING && static_cast<StringObject *>(val.ref.get())->literal) {
		if (slot.type == ValueType::STRING && slot.ref.use_count() == 1 && !static_cast<StringObject *>(slot.ref.get())->literal) {
			static_cast<StringObject *>(slot.ref.get())->value = static_cast<StringObject *>(val.ref.get())->value;
			slot.isConst = val.isConst;
			slot.isLocked = val.isLocked;
			return;
		}
		val = ownString(std::move(val));
	}
	slot = std::move(val);
}
// the string last read from a class's static field through a subclass or an instance; only compared, never dereferenced
static const void *borrowedStr = nullptr;

// truthiness as `if` sees it: an object with __to_bool__ answers for itself
static bool truthyOf(const Value &v, int line, int col, const std::shared_ptr<Env> &g, const std::function<Value(MethodCallExpr *)> &mr,
	const std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> &ir) {
	if (v.type == ValueType::INSTANCE) {
		auto d = tryCastDunder(v, "__to_bool__", line, col, g, mr, ir);
		if (d.first)
			return d.second.isTruthy();
	}
	return v.isTruthy();
}

// `a | b` / `a & b` (OP_JUMP_SET_OR / OP_JUMP_SET_AND): true when the left value alone is the result (not a set, and it decides: truthy for `|`, falsy for `&`)
__attribute__((noinline)) static bool setBarShortCircuit(const Value &v0, bool isOr, int line, int col, const std::shared_ptr<Env> &g, const std::function<Value(MethodCallExpr *)> &mr,
	const std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> &ir) {
	const Value &v = v0.type == ValueType::REFERENCE && v0.get_ptr_safe() ? *v0.get_ptr_safe() : v0;
	return v.type != ValueType::SET && truthyOf(v, line, col, g, mr, ir) == isOr;
}
// D211: `s.replace(%old = "a", %new = "b")` on a built-in value: the named-argument packs (made by `__kwp`) are bound to the positions of the method's signature row
// (src/strict_sigs.cpp, the one table of parameter names). The plan is cached at the call site: the receiver kind and the names are its key.
__attribute__((noinline)) static bool hasPctArg(const std::vector<ValueExpr *> &args) {
	for (auto *a : args)
		if (a->val.type == ValueType::PAIRED && static_cast<PairedObject *>(a->val.ref.get())->pct) return true;
	return false;
}
__attribute__((noinline)) std::vector<Value> bindNamedMethodValues(const Value &recvIn, const std::string &method, const std::vector<Value> &args, int line, int col) {
	const Value &recv = recvIn.type == ValueType::REFERENCE && recvIn.get_ptr_safe() ? *recvIn.get_ptr_safe() : recvIn;
	const char *scope = recv.type == ValueType::STRING ? "str" : recv.type == ValueType::LIST ? "list" : recv.type == ValueType::TUPLE ? "tuple" : recv.type == ValueType::SET ? "set" : recv.type == ValueType::DICT ? "dict"
		: (recv.type == ValueType::INT || recv.type == ValueType::FLOAT || recv.type == ValueType::BIGINT) ? "num" : recv.type == ValueType::RANGE ? "range" : recv.type == ValueType::BYTES ? "bytes" : recv.type == ValueType::VECTOR ? "vector" : "";
	std::string shown = std::string(typeName(recv.type)) + "." + method + "()";
	const std::string scopeKey = scope;
	auto &rows = strictRows(scopeKey, method);
	if (rows.empty()) throw UnknownArgumentError(shown + " has no parameter names to bind (named arguments need a built-in method with a documented signature)", line, col);
	std::vector<std::string> given;
	std::vector<Value> vals;
	for (const Value &a : args) {
		if (a.type == ValueType::PAIRED && static_cast<PairedObject *>(a.ref.get())->pct) {
			auto &pr = static_cast<PairedObject *>(a.ref.get())->pairs[0];
			given.push_back(pr.first.asString());
			vals.push_back(pr.second);
		} else {
			given.push_back("");
			vals.push_back(a);
		}
	}
	NamedPlan pl = strictPlanNames(rows, given, shown);
	if (!pl.ok) {
		if (pl.kind == "unknown") throw UnknownArgumentError(pl.error, line, col);
		if (pl.kind == "twice" || pl.kind == "arity") throw TooManyArgumentsError(pl.error, line, col);
		throw MissingArgumentError(pl.error, line, col);
	}
	std::vector<Value> out;
	for (size_t p = 0; p < pl.src.size(); p++) {
		if (pl.src[p] >= 0) { out.push_back(vals[pl.src[p]]); continue; }
		std::string text;
		char k = strictDefaultKind(pl.fill[p], &text);
		out.push_back(k == 'b' ? Value::Bool(text == "true") : k == 's' ? Value::String(text) : k == 'n' ? Value::None() : k == 'f' ? Value::Float(atof(text.c_str())) : Value::Int(atoll(text.c_str())));
	}
	return out;
}
static void bindNamedMethodArgs(const Value &recv, const std::string &method, std::vector<ValueExpr *> &args, int line, int col) {
	std::vector<Value> vals;
	vals.reserve(args.size());
	for (auto *a : args) vals.push_back(a->val);
	vals = bindNamedMethodValues(recv, method, vals, line, col);
	for (auto *a : args) delete a;
	args.clear();
	for (Value &v : vals) args.push_back(new ValueExpr(std::move(v)));
}
// OP_SET_OR / OP_SET_AND: union / intersection of two sets, else `a or b` / `a and b` on the two values
__attribute__((noinline)) static Value setBarJoin(bool isOr, const Value &a, const Value &b, int line, int col, const std::shared_ptr<Env> &g, const std::function<Value(MethodCallExpr *)> &mr,
	const std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> &ir) {
	const Value &da = a.type == ValueType::REFERENCE && a.get_ptr_safe() ? *a.get_ptr_safe() : a;
	const Value &db = b.type == ValueType::REFERENCE && b.get_ptr_safe() ? *b.get_ptr_safe() : b;
	if (da.type == ValueType::SET) {
		if (db.type != ValueType::SET)
			throw TypeError(string("a set ") + (isOr ? "| " : "& ") + "needs a set on the right, got " + string(typeName(db.type)) + " (use `" + (isOr ? "or" : "and") + "` for a logical test)", line, col);
		return EvaluateConstBinary(isOr ? TokenType::BITWISE_OR : TokenType::BITWISE_AND, da, db);
	}
	return truthyOf(a, line, col, g, mr, ir) == isOr ? a : b;
}

// NameError with a "did you mean" for the closest defined name
static LangError undefinedName(const string &key, Env *env, int line, int col) {
	const string name = key.substr(0, key.find('@')); // a nested function's hidden key ("inner@outer#3") shows as the name written
	std::vector<string> names;
	for (Env *e = env; e; e = e->parent.get())
		for (auto &kv : e->vars)
			if (kv.first.find('@') == string::npos)
				names.push_back(kv.first);
	LangError err = NameError("Undefined variable '" + name + "'", line, col);
	for (Env *e = env; e; e = e->parent.get()) // `import "m.ymm"` makes the namespace `m` only: a bare name of the module is not defined here
		for (auto &kv : e->vars)
			if (kv.second.value.type == ValueType::DICT && isModuleValue(kv.second.value) && static_cast<DictObject *>(kv.second.value.ref.get())->items.count(Value::String(name))) {
				err.help("'" + name + "' is in the namespace '" + kv.first + "': write " + kv.first + "." + name);
				return err;
			}
	string guess = foreignErrorName(name);
	if (guess.empty())
		guess = closestMatch(name, names);
	if (!guess.empty())
		err.help("did you mean '" + guess + "'?");
	else
		err.help("declare it first: let " + name + " = ...");
	return err;
}

namespace {
// Building a VM (value stack, frames, Env) and the chunk that calls the function costs more than most dunders run: finished ones are kept and used again.
struct NestedVM {
	VM vm;
	Chunk call; // OP_CALL n, OP_RETURN
	NestedVM() {
		call.write(OpCode::OP_CALL, 0, 0);
		call.write((uint8_t)0, 0, 0);
		call.write(OpCode::OP_RETURN, 0, 0);
		vm.leave();
	}
};
YLANG_VM_TLS std::vector<std::unique_ptr<NestedVM>> idleVMs;

struct NestedUse {
	std::unique_ptr<NestedVM> n;
	NestedUse() {
		if (idleVMs.empty())
			n = std::make_unique<NestedVM>();
		else {
			n = std::move(idleVMs.back());
			idleVMs.pop_back();
		}
		taskCtx().activeVMs.push_back(&n->vm);
		n->vm.active = true;
	}
	~NestedUse() { // after an error the frames and the stack are mid-call: everything is reset, and references to its locals are dead
		VM &vm = n->vm;
		if (vm.stackLife->any)
			vm.stackLife = std::make_shared<StackLife>(&vm.stack);
		vm.stack.clear();
		vm.frames.clear();
		vm.globalsStack.clear();
		vm.pendingErrors.clear();
		vm.importStack.clear();
		vm.moduleDir.clear();
		vm.globals.reset();
		vm.homeGlobals.reset();
		vm.leave();
		if (idleVMs.size() < 8)
			idleVMs.push_back(std::move(n));
	}
};
} // namespace

Value callNested(const std::shared_ptr<Env> &g, const std::function<Value(MethodCallExpr *)> &mr, const std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> &ir,
	const Value &fn, const Value *args, size_t count, int l, int c) {
	if (count > 250)
		throw TooManyArgumentsError("Too many arguments for a bound method", l, c);
	VM *outer = taskCtx().activeVMs.empty() ? nullptr : taskCtx().activeVMs.back();
	NestedUse use;
	VM &vm = use.n->vm;
	vm.globals = g;
	vm.methodResolver = mr;
	vm.importResolver = ir;
	if (outer) { // a function of the main program called from inside a module's function runs against the main program's globals
		vm.homeGlobals = outer->homeGlobals;
		vm.moduleDir = outer->moduleDir;
	}
	Chunk &ch = use.n->call;
	ch.code[1] = (uint8_t)count;
	ch.lines[0] = ch.lines[1] = ch.lines[2] = l;
	ch.columns[0] = ch.columns[1] = ch.columns[2] = c;
	vm.stack.insert(vm.stack.end(), args, args + count);
	vm.stack.push_back(fn);
	vm.run(ch);
	return vm.stack.empty() ? Value::None() : std::move(vm.stack.back());
}

// run one method to completion on a nested VM (bound methods, field initialisers)
static Value callMethodNested(const std::shared_ptr<Env> &g, const std::function<Value(MethodCallExpr *)> &mr,
	const std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> &ir,
	const Value &self, ClassObject *owner, const Value &func, const std::vector<Value> &args, int l, int c) {
	Value cv;
	cv.type = ValueType::CLASS;
	// `obj` is the class of the object the method runs on, not the class that defines it
	ClassObject *objCls = self.type == ValueType::INSTANCE ? static_cast<InstanceObject *>(self.ref.get())->klass : self.type == ValueType::CLASS ? static_cast<ClassObject *>(self.ref.get()) : owner;
	cv.ref = std::shared_ptr<HeapObject>(objCls, [](HeapObject *) {});
	std::vector<Value> all{self, cv};
	all.insert(all.end(), args.begin(), args.end());
	return callNested(g, mr, ir, func, all.data(), all.size(), l, c);
}

std::pair<bool, Value> traverseToList(Value obj, std::shared_ptr<Env> g, std::function<Value(MethodCallExpr *)> mr, std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> ir, int l, int c) {
	auto d = tryCastDunder(obj, "__traverse__", l, c, g, mr, ir);
	if (!d.first)
		return {false, obj};
	Value it = d.second;
	std::vector<Value> out;
	if (it.type == ValueType::LIST)
		out = static_cast<ListObject *>(it.ref.get())->elements;
	else if (it.type == ValueType::TUPLE)
		out = static_cast<TupleObject *>(it.ref.get())->elements;
	else if (it.type == ValueType::SET) {
		auto &el = static_cast<SetObject *>(it.ref.get())->elements;
		out.assign(el.begin(), el.end());
	} else if (it.type == ValueType::STRING) {
		for (char ch : it.asString())
			out.push_back(Value::String(string(1, ch)));
	} else if (it.type == ValueType::VECTOR)
		out = static_cast<VectorObject *>(it.ref.get())->elements;
	else if (it.type == ValueType::RANGE) { // the same values as a `for` loop
		auto *r = static_cast<RangeObject *>(it.ref.get());
		if (r->step == 0 || std::abs(r->end - r->start) / std::abs(r->step) > 1000000)
			throw MemoryError("MemoryError: Range too large to convert to list", l, c);
		for (long long k = 0;; k++) {
			const double v = rangeNth(r, k);
			if (r->step > 0 ? (r->endInclusive ? v > r->end : v >= r->end) : (r->endInclusive ? v < r->end : v <= r->end))
				break;
			out.push_back(r->isFloat ? Value::Float(v) : Value::Int((long long)v));
		}
	} else if (it.type == ValueType::INSTANCE) {
		ClassObject *owner = nullptr;
		for (auto *a : static_cast<InstanceObject *>(it.ref.get())->klass->mro)
			if (a->methods.count("__advance__")) {
				owner = a;
				break;
			}
		if (!owner)
			throw TypeError("Iterator object missing '__advance__' method", l, c);
		for (long long step = 0;; step++) {
			try {
				out.push_back(callMethodNested(g, mr, ir, it, owner, owner->methods["__advance__"].func, {Value::Int(step)}, l, c));
			} catch (const LangError &e) {
				if (e.type == "IteratorError")
					break;
				throw;
			}
		}
	} else
		throw TypeError("__traverse__ must return a list, tuple, set, string, vector, range or an iterator object", l, c);
	return {true, Value::List(out)};
}

#ifdef YLANG_OPSTATS
#include <cstdio>
#include <cstdlib>
static unsigned long long g_pairHits[256][256], g_tripleHits;
static unsigned g_prevOp = 0;
static void opStatDump() {
	struct E { unsigned long long n; unsigned a, b; };
	std::vector<E> v;
	unsigned long long total = 0;
	for (unsigned a = 0; a < 256; a++)
		for (unsigned b = 0; b < 256; b++)
			if (g_pairHits[a][b]) {
				v.push_back({g_pairHits[a][b], a, b});
				total += g_pairHits[a][b];
			}
	std::sort(v.begin(), v.end(), [](const E &x, const E &y) { return x.n > y.n; });
	fprintf(stderr, "OPSTATS total %llu\n", total);
	for (size_t i = 0; i < v.size() && i < 25; i++)
		fprintf(stderr, "%5.1f%% %s -> %s\n", 100.0 * v[i].n / total, OpCodeToString((OpCode)v[i].a).c_str(), OpCodeToString((OpCode)v[i].b).c_str());
}
void opStatHit(unsigned op) {
	static bool reg = (atexit(opStatDump), true);
	(void)reg;
	g_pairHits[g_prevOp][op]++;
	g_prevOp = op;
}
#endif
// Loop back-edge budget (concurrency proposal Q3, phase 1 measurement). Off by default: with -DYLANG_BACKEDGE_BUDGET every loop
// turn decrements a per-task counter; at zero it is refilled and the expiry counted (phase 2 will switch tasks there instead).
#ifdef YLANG_BACKEDGE_BUDGET
struct BackedgeReport { // prints how often the budget ran out, to check the counter in the measurement build
	~BackedgeReport() { fprintf(stderr, "back-edge budget expired %ld times\n", g_hot.backedgeExpiries); }
} g_backedgeReport;
#define YLANG_BACKEDGE_TICK(call) \
	do { \
		if (__builtin_expect(--g_hot.backedgeBudget <= 0, 0)) { \
			g_hot.backedgeBudget = 10000; \
			g_hot.backedgeExpiries++; \
		} \
	} while (0)
#else
#define YLANG_BACKEDGE_TICK(call) \
	do { \
		if (g_concActive && --g_hot.backedgeBudget <= 0) \
			concPreempt(call); \
	} while (0)
#endif
// out of line: the interpreter loop stays as it was for programs that never spawn
__attribute__((noinline)) static void markEarlyExit(int on, bool alsoPending) {
	g_hot.earlyExit = on;
	if (alsoPending)
		g_hot.pendingWarning = true;
}
__attribute__((noinline)) static void raisePendingTasks() { // the error of a task that failed and was never joined, where its scope ends (throws)
	if (g_concRaisePending)
		g_concRaisePending();
}
__attribute__((noinline)) static void mergeUnwound(LangError &e) {
	if (g_concMergeUnwound)
		g_concMergeUnwound(e);
}

// the stream made at `ip` feeds a comprehension that may put the loop variable itself in its result (OP_FOR_ITER refMask bit 0x40, after the counter's constant):
// a dict's keys are copied for it. A loop statement binds copies anyway.
static bool keepsKeys(const uint8_t *ip) {
	ip += *ip == (uint8_t)OpCode::OP_CONSTANT ? 2 : *ip == (uint8_t)OpCode::OP_CONSTANT_LONG ? 3 : 0;
	return *ip == (uint8_t)OpCode::OP_FOR_ITER && (ip[4] & 0x40);
}

void VM::run(Chunk &chunk) {
	// run() nested through natives and dunders uses the C stack; refuse before it overflows
	int &runDepth = g_hot.runDepth;
	if (runDepth >= 500)
		throw RecursionError("Maximum recursion depth exceeded (500 nested native-to-VM calls). Check the base case of the recursive function.", 0, 0);
	struct RunDepthGuard {
		int &d;
		explicit RunDepthGuard(int &depth) : d(depth) { d++; }
		~RunDepthGuard() { d--; }
	} runDepthGuard(runDepth);
#ifdef USE_COMPUTED_GOTOS
	quickenChunk(chunk);
#endif
	runChunks.push_back(&chunk);
	struct RunChunkGuard {
		std::vector<Chunk *> &v;
		~RunChunkGuard() { v.pop_back(); }
	} runChunkGuard{runChunks};
	CallFrame mainFrame;
	mainFrame.function = nullptr;
	mainFrame.ip = chunk.code.data();
	mainFrame.basePointer = runBaseOverride >= 0 ? runBaseOverride : (int)stack.size();
	runBaseOverride = -1;
	frames.push_back(mainFrame);
	const size_t runBase = frames.size() - 1; // frames below belong to an outer run()
	frame = &frames.back();
	uint8_t *ip = frame->ip; // a register, not this->ip: synced around callValue, the only code that switches frames
	Value pendingReturn = Value::NoType();
	bool isReturning = false;
	// the error a finally block runs for lives in the VM so the GC sees it
	pendingErrors.emplace_back(Value::NoType());
	struct PendingGuard {
		std::deque<Value> &d;
		~PendingGuard() { d.pop_back(); }
	} pendingGuard{pendingErrors};
	Value &pendingError = pendingErrors.back();
	bool isHandlingError = false;
	// source position of the running instruction, read from the chunk only when something (an error) asks
	struct LazyPos {
		const uint8_t *const &start;
		Chunk *const &chunk;
		bool isCol;
		operator int() const {
			if (!start || !chunk)
				return 0;
			size_t off = (size_t)(start - chunk->code.data());
			const auto &v = isCol ? chunk->columns : chunk->lines;
			return off < v.size() ? v[off] : 0;
		}
	};
	Chunk *currentChunk = frame->function ? frame->function->chunk : &chunk;
	const uint8_t *instrStart = nullptr;
	unsigned wideHi = 0; // OP_WIDE: high byte of the next name operand (0 for a plain one-byte operand)
	auto callSynced = [&](Value callee, int argCount, int l, int c) {
		this->ip = ip;
		callValue(callee, argCount, l, c);
		ip = this->ip;
		currentChunk = frame->function ? frame->function->chunk : &chunk;
	};
	// positional call of a plain function: bind the arguments where they lie on the stack and enter it (false: nothing done, take the general path)
	auto inlineCall = [&](FunctionObject *fn, int argCount, uint8_t *retIp) YLANG_FORCE_INLINE -> bool {
		if (fn->plainCall < 0) {
			fn->plainCall = 1;
			for (const ParamSpec &p : fn->params)
				if (p.isVariadic || p.isKwargs || p.mode == CopyMode::DEEP)
					fn->plainCall = 0;
				else if (p.spec && fn->plainCall)
					fn->plainCall = 2;
			if (!fn->captured.empty())
				fn->plainCall = 0; // a closure's call pushes its captured values: general path
		}
		const size_t base = stack.size() - argCount;
		if (!fn->plainCall || fn->isCached || (size_t)argCount != fn->params.size() || (fn->owner && argCount >= 2 && stack[base + 1].type != ValueType::CLASS))
			return false;
		for (int i = 0; i < argCount; i++) {
			const Value &a = stack[base + i];
			const ValueType pt = fn->params[i].type;
			if (a.type == ValueType::PAIRED || a.type == ValueType::OMIT_MARKER || (pt != ValueType::NOTYPE && a.type != pt && !(pt == ValueType::FLOAT && a.type == ValueType::INT)))
				return false;
			if (fn->plainCall == 2 && fn->params[i].spec && !paramFits(fn->params[i], a))
				return false;
		}
		for (int i = 0; i < argCount; i++) {
			Value &a = stack[base + i];
			const ParamSpec &p = fn->params[i];
			if (p.mode == CopyMode::SHALLOW && a.ref && !fn->keepArgFlags && !(p.isConst && isModuleValue(a)) && !readInPlace(p, a)) {
				a = shallowCopy(a); // a no-op for anything but list/set/tuple/dict
				if (a.type == ValueType::INSTANCE && !(i == 0 && (fn->owner || p.name == "self")))
					bindCopyHook(a); // a plain argument runs __copy__ (ruling 3); the receiver is not copied
			}
			if (p.isConst) {
				a.isConst = true;
				if (a.type == ValueType::REFERENCE)
					a.frozen = false;
			}
			else if (a.type != ValueType::REFERENCE && a.type != ValueType::INSTANCE && !(fn->owner && i == 0) && !fn->keepArgFlags)
				a.isConst = false; // (a const receiver stays const) a const argument is not const in the callee unless the parameter says `const` (ruling 3)
			if (p.type != ValueType::NOTYPE) {
				if (p.type == ValueType::FLOAT && a.type == ValueType::INT) {
					a = Value::Float((double)a.iVal);
					a.isConst = p.isConst;
				}
				a.isLocked = true;
			}
		}
		if (frame)
			frame->ip = retIp;
		frames.emplace_back();
		CallFrame &nf = frames.back();
		nf.function = fn;
		nf.ip = fn->chunk->code.data();
		nf.basePointer = (int)base;
		if (anyModuleLoaded)
			switchGlobals(*this, fn, nf);
		frame = &nf;
		ip = nf.ip;
		currentChunk = fn->chunk;
		return true;
	};
	LazyPos line{instrStart, currentChunk, false}, col{instrStart, currentChunk, true};
#ifdef USE_COMPUTED_GOTOS
	static void *dispatch_table[] = {
		&&TARGET_OP_CONSTANT, &&TARGET_OP_CONSTANT_LONG, &&TARGET_OP_TRUE,
		&&TARGET_OP_FALSE, &&TARGET_OP_NONE, &&TARGET_OP_NOTYPE,

		// Variables & Scope
		&&TARGET_OP_DEFINE_VAR, &&TARGET_OP_GET_VAR, &&TARGET_OP_SET_VAR,
		&&TARGET_OP_DEEP_COPY, &&TARGET_OP_REF_LOCAL, &&TARGET_OP_DEFINE_REF,
		&&TARGET_OP_REF_VAR, &&TARGET_OP_REF_INDEX, &&TARGET_OP_SET_REF,
		&&TARGET_OP_SHALLOW_COPY, &&TARGET_OP_MULTI_SET,
		&&TARGET_OP_GET_LOCAL, &&TARGET_OP_SET_LOCAL, &&TARGET_OP_INC_LOCAL,
		&&TARGET_OP_SET_FLAGS, &&TARGET_OP_REF_PROPERTY, &&TARGET_OP_DELETE,

		// Arithmetic & Logic
		&&TARGET_OP_ADD, &&TARGET_OP_SUB, &&TARGET_OP_MUL, &&TARGET_OP_DIV, &&TARGET_OP_FAST_IADD, &&TARGET_OP_FAST_ISUB, &&TARGET_OP_FAST_IMUL, &&TARGET_OP_FAST_IDIV, &&TARGET_OP_FAST_FADD, &&TARGET_OP_FAST_FSUB, &&TARGET_OP_FAST_FMUL, &&TARGET_OP_FAST_FDIV, &&TARGET_OP_FAST_SADD, &&TARGET_OP_CTLE_TICK,
		&&TARGET_OP_FLOOR_DIV, &&TARGET_OP_MOD, &&TARGET_OP_POW,
		&&TARGET_OP_IADD, &&TARGET_OP_ISUB, &&TARGET_OP_IMUL,
		&&TARGET_OP_IDIV, &&TARGET_OP_IFLOOR_DIV, &&TARGET_OP_IMOD,
		&&TARGET_OP_IPOW, &&TARGET_OP_DUP, &&TARGET_OP_DUP_2, &&TARGET_OP_EQ,
		&&TARGET_OP_NEQ, &&TARGET_OP_LT, &&TARGET_OP_GT, &&TARGET_OP_LTE,
		&&TARGET_OP_GTE, &&TARGET_OP_COLON, &&TARGET_OP_STRICT_NEQ,
		&&TARGET_OP_NOT, &&TARGET_OP_AND, &&TARGET_OP_OR, &&TARGET_OP_XOR,
		&&TARGET_OP_IS, &&TARGET_OP_IN, &&TARGET_OP_IS_NOT,
		&&TARGET_OP_STRICT_EQ, &&TARGET_OP_IS_IN, &&TARGET_OP_IS_NOT_IN,
		&&TARGET_OP_NXOR, &&TARGET_OP_NAND, &&TARGET_OP_NOR,
		&&TARGET_OP_NEGATE, &&TARGET_OP_SHIELD_END, &&TARGET_OP_DECREMENT,
		&&TARGET_OP_BITWISE_AND, &&TARGET_OP_BITWISE_OR, &&TARGET_OP_BITWISE_XOR,
		&&TARGET_OP_BITWISE_NOT, &&TARGET_OP_BITWISE_SHL, &&TARGET_OP_BITWISE_SHR,
		&&TARGET_OP_PRE_INCREMENT, &&TARGET_OP_PRE_DECREMENT,

		// Containers
		&&TARGET_OP_BUILD_LIST, &&TARGET_OP_BUILD_TUPLE,
		&&TARGET_OP_BUILD_SET, &&TARGET_OP_BUILD_DICT,
		&&TARGET_OP_UNPACK_DICT, &&TARGET_OP_BUILD_RANGE,
		&&TARGET_OP_BUILD_VECTOR, &&TARGET_OP_BUILD_FSTRING,
		&&TARGET_OP_BUILD_FILE, &&TARGET_OP_BUILD_SLICE,

		// OOP
		&&TARGET_OP_CLASS, &&TARGET_OP_METHOD, &&TARGET_OP_GET_PROPERTY,
		&&TARGET_OP_SET_PROPERTY, &&TARGET_OP_INC_PROPERTY, &&TARGET_OP_CLASS_FIELD, &&TARGET_OP_SUPER,

		// Comprehension
		&&TARGET_OP_LIST_APPEND, &&TARGET_OP_SET_ADD, &&TARGET_OP_DICT_SET,
		&&TARGET_OP_LIST_TO_TUPLE, &&TARGET_OP_LIST_TO_VECTOR,

		// Access & Calls
		&&TARGET_OP_GET_INDEX, &&TARGET_OP_SET_INDEX, &&TARGET_OP_INC_INDEX, &&TARGET_OP_INVOKE,
		&&TARGET_OP_CALL,

		// Control Flow
		&&TARGET_OP_JUMP, &&TARGET_OP_JUMP_IF_FALSE, &&TARGET_OP_LOOP,
		&&TARGET_OP_RETURN, &&TARGET_OP_TO_STREAM, &&TARGET_OP_JUMP_IF_NOT_LT,
		&&TARGET_OP_BREAK, &&TARGET_OP_CONTINUE, &&TARGET_OP_SKIP,
		&&TARGET_OP_SHIELD_BEGIN, &&TARGET_OP_FOR_ITER, &&TARGET_OP_SKIP_ITER,
		&&TARGET_OP_SWITCH_TABLE,

		// Errors & Systems
		&&TARGET_OP_THROW, &&TARGET_OP_POP_CHECK, &&TARGET_OP_IMPORT,
		&&TARGET_OP_POP, &&TARGET_OP_DEBUG_NAME, &&TARGET_OP_REPL_PRINT, &&TARGET_OP_TRY_ENTER,
		&&TARGET_OP_TRY_EXIT, &&TARGET_OP_CATCH, &&TARGET_OP_RETHROW,
		&&TARGET_OP_END_FINALLY, &&TARGET_OP_CHECK_TYPE,
		&&TARGET_OP_SET_LOCAL_POP, &&TARGET_OP_ARITH_LOCAL, &&TARGET_OP_POP_JUMP_IF_FALSE,
		&&TARGET_OP_SPREAD_ARG, &&TARGET_OP_SPREAD_EXPAND, &&TARGET_OP_UNPACK_DICT_REF, &&TARGET_OP_INCDEC, &&TARGET_OP_UNPACK_N, &&TARGET_OP_JUMP_IF_NOT_OBJECT, &&TARGET_OP_BIND_ALIAS, &&TARGET_OP_IS_IN_CONST, &&TARGET_OP_BUILD_LIST_CONST,
		// quickened instructions (same order as the OpCode enum)
		&&TARGET_OP_Q_GET2, &&TARGET_OP_Q_LL_BIN, &&TARGET_OP_Q_LK_BIN, &&TARGET_OP_Q_LL_CMPJ, &&TARGET_OP_Q_LK_CMPJ, &&TARGET_OP_Q_CMPJ,
		&&TARGET_OP_Q_BIN_SC_SLP, &&TARGET_OP_Q_BIN_SC_CT_SLP, &&TARGET_OP_Q_SC_SLP, &&TARGET_OP_Q_SC_CT_SLP, &&TARGET_OP_Q_POP_LOOP, &&TARGET_OP_Q_GETVAR_CALL,
		&&TARGET_OP_JUMP_SET_OR, &&TARGET_OP_JUMP_SET_AND, &&TARGET_OP_SET_OR, &&TARGET_OP_SET_AND, &&TARGET_OP_SET_XOR, &&TARGET_OP_WIDE, &&TARGET_OP_UNPACK_STREAMS, &&TARGET_OP_POP_UNDER, &&TARGET_OP_REF_INDEX_ARG};
#endif
	// the name operand just read: its low byte, plus the high byte an OP_WIDE prefix left (once)
	auto wideName = [&](auto &p) -> size_t {
		size_t n = (size_t)*p++ + wideHi;
		wideHi = 0;
		return n;
	};
	// the target of `let r = @x`: a wide variable name has its own OP_WIDE prefix
	auto refTargetOp = [&](auto &p) -> OpCode {
		if (static_cast<OpCode>(*p) == OpCode::OP_WIDE) {
			wideHi = (unsigned)p[1] << 8;
			p += 2;
		}
		return static_cast<OpCode>(*p++);
	};
	auto binaryDunderSlow = [&](Value a, Value b, const string &leftOp, const string &rightOp, int atLine, int atCol) -> bool {
		if (a.type == ValueType::INSTANCE) {
			auto *instanceA = static_cast<InstanceObject *>(a.ref.get());
			ClassObject *clsA = instanceA->klass;
			ClassObject::MethodInfo *methodA = nullptr;
			for (auto *ancestor : clsA->mro) {
				auto mit = ancestor->methods.find(leftOp);
				if (mit != ancestor->methods.end()) {
					methodA = &mit->second;
					break;
				}
			}
			if (methodA) {
				stack.push_back(a);
				Value objVal;
				objVal.type = ValueType::CLASS;
				objVal.ref = borrowRef(clsA);
				stack.push_back(objVal);
				stack.push_back(b);
				callSynced(methodA->func, 3, atLine, atCol);
				return true;
			}
		}
		if (b.type == ValueType::INSTANCE) {
			auto *instanceB = static_cast<InstanceObject *>(b.ref.get());
			ClassObject *clsB = instanceB->klass;
			ClassObject::MethodInfo *methodB = nullptr;
			for (auto *ancestor : clsB->mro) {
				auto mit = ancestor->methods.find(rightOp);
				if (mit != ancestor->methods.end()) {
					methodB = &mit->second;
					break;
				}
			}
			if (methodB) {
				stack.push_back(b);
				Value objVal;
				objVal.type = ValueType::CLASS;
				objVal.ref = borrowRef(clsB);
				stack.push_back(objVal);
				stack.push_back(a);
				callSynced(methodB->func, 3, atLine, atCol);
				return true;
			}
		}
		return false;
	};
	// a field is private/protected as declared by the nearest class in the MRO that declares it
	auto memberAllowed = [&](AccessLevel access, ClassObject *decl, const string *method = nullptr) {
		ClassObject *callerCls = frame->function ? frame->function->owner : nullptr;
		if (!callerCls)
			return false;
		if (access == AccessLevel::PRIVATE)
			return callerCls == decl;
		if (std::find(callerCls->mro.begin(), callerCls->mro.end(), decl) != callerCls->mro.end())
			return true;
		// a parent's code calls its own protected method, and the object's class has overridden it (the template-method pattern)
		if (method && std::find(decl->mro.begin(), decl->mro.end(), callerCls) != decl->mro.end())
			for (auto *c : callerCls->mro)
				if (auto it = c->methods.find(*method); it != c->methods.end())
					return it->second.access != AccessLevel::PRIVATE;
		return false;
	};
	// the per-name-constant cache entry of the running chunk (lazily sized)
	auto attrCacheOf = [&](size_t nameIdx) -> Chunk::AttrCache & {
		auto &ac = currentChunk->attrCache;
		if (ac.size() < currentChunk->constants.size())
			ac.resize(currentChunk->constants.size());
		return ac[nameIdx];
	};
	auto checkFieldAccess = [&](ClassObject *targetClass, const string &name, int atLine, int atCol) {
		ClassObject *first = nullptr;
		for (auto *decl : targetClass->mro) {
			auto it = decl->fieldAccess.find(name);
			if (it == decl->fieldAccess.end())
				continue;
			if (it->second == AccessLevel::PUBLIC || memberAllowed(it->second, decl))
				return;
			if (!first)
				first = decl;
		}
		if (first) {
			bool priv = first->fieldAccess[name] == AccessLevel::PRIVATE;
			throw AccessError("Cannot access " + string(priv ? "private" : "protected") + " field '" + name + "' of '" + first->name + "'", atLine, atCol)
				.help(priv ? "a private field can only be used by methods of '" + first->name + "'"
							  : "a protected field can only be used by '" + first->name + "' and its subclasses");
		}
	};
	// const / `:=` flags of the nearest class that declared the field
	auto fieldFlagsOf = [&](ClassObject *cls, const string &name) -> uint8_t {
		for (auto *c : cls->mro) {
			auto it = c->fieldFlags.find(name);
			if (it != c->fieldFlags.end())
				return it->second;
		}
		return 0;
	};
	// declared union / collection type of a field (`let self.l: list[int]`): the OP_CHECK_TYPE right before this declaration holds it
	auto declSpec = [&](const string &name) -> std::shared_ptr<TypeSpec> {
		const uint8_t *p = ip - 6;
		if (p >= currentChunk->code.data() && p[0] == (uint8_t)OpCode::OP_CHECK_TYPE && currentChunk->constants[p[2]].asString() == name) {
			const auto &sp = currentChunk->typeSpecs[p[1]];
			if (!sp->args.empty() || !sp->alts.empty() || sp->base == ValueType::BIGINT || (sp->base == ValueType::INSTANCE && !sp->className.empty() && isEnumTypeName(sp->className))) // an enum field: members are plain ints / strs, the class lock cannot see them
				return sp;
		}
		return nullptr;
	};
	auto fieldSpecOf = [&](ClassObject *cls, const string &name) -> std::shared_ptr<TypeSpec> {
		for (auto *c : cls->mro) {
			auto it = c->fieldSpecs.find(name);
			if (it != c->fieldSpecs.end())
				return it->second;
		}
		return nullptr;
	};
	// a plain assignment `x.f = v` may not touch a const field or change the type of a locked one
	auto checkFieldWrite = [&](ClassObject *cls, const string &name, const Value *old, Value &val, const string &what, int atLine, int atCol) {
		uint8_t fl = fieldFlagsOf(cls, name);
		if (fl & 1)
			throw ConstError("Cannot assign to const field '" + what + "'", atLine, atCol);
		if (((fl & 2) || (old && old->isLocked)) && old && old->type != ValueType::NOTYPE && old->type != val.type) {
			if (old->type == ValueType::FLOAT && val.type == ValueType::INT) // a float field takes an int like a typed variable does
				val = Value::Float((double)val.iVal);
			else if (old->type == ValueType::INT && val.type == ValueType::BIGINT) { // a field declared bigint may hold a small number as an int
				auto sp = fieldSpecOf(cls, name);
				if (!sp || sp->base != ValueType::BIGINT)
					throw TypeError("Cannot change type of locked field '" + what + "': it holds int(), got bigint()", atLine, atCol);
			} else if (!(old->type == ValueType::BIGINT && val.type == ValueType::INT))
				throw TypeError("Cannot change type of locked field '" + what + "': it holds " + typeSpecName(old->type) + ", got " + typeSpecName(val.type), atLine, atCol);
		}
	};
	// `let g = obj.method`: a function that remembers its object
	auto bindMethod = [&](const Value &self, ClassObject *owner, const Value &func) -> Value {
		if (func.type != ValueType::FUNCTION && func.type != ValueType::OVERLOAD)
			return func;
		auto g = globals;
		auto mr = methodResolver;
		auto ir = importResolver;
		Value bound = Value::Native([self, owner, func, g, mr, ir](const std::vector<Value> &args, int l, int c) -> Value {
			return callMethodNested(g, mr, ir, self, owner, func, args, l, c);
		});
		static_cast<NativeFunctionObject *>(bound.ref.get())->held = {self, func};
		return bound;
	};
	// only objects have dunders: decide that before building any name string or copying operands
	// an operator an object cannot take part in without its dunder (never silently treated as 0)
	auto refuseOperands = [&](const Value &a, const Value &b, const std::string_view op, int atLine, int atCol) {
		static const std::pair<std::string_view, std::string_view> ops[] = {{"__plus__", "+"}, {"__minus__", "-"}, {"__times__", "*"}, {"__divide__", "/"}, {"__int_divide__", "//"}, {"__modulo__", "%"}, {"__power__", "**"}, {"__bit_and__", "&&"}, {"__bit_or__", "||"}, {"__bit_xor__", "^^"}, {"__bit_shl__", "<<"}, {"__bit_shr__", ">>"}};
		for (auto &o : ops) {
			if (o.first != op)
				continue;
			auto isStr = [](const Value &v) { return v.type == ValueType::STRING; };
			if (op == "__plus__" && (isStr(a) || isStr(b)))
				return; // text + object joins the object's text
			auto name = [](const Value &v) {
				return v.type == ValueType::INSTANCE ? static_cast<InstanceObject *>(v.ref.get())->klass->name : string(typeName(v.type)) + "()";
			};
			const Value &obj = a.type == ValueType::INSTANCE ? a : b;
			throw TypeError("Unsupported operand types for " + string(o.second) + ": " + name(a) + " and " + name(b), atLine, atCol)
				.help("define " + string(op) + " (or __r_" + string(op.substr(2)) + " for the right-hand side) in class '" + static_cast<InstanceObject *>(obj.ref.get())->klass->name + "'");
		}
	};
	// (line/col are passed as they are, LazyPos or int: turning a LazyPos into a number reads the chunk's line table, which
	// every generic operator did before it even knew whether an object was involved)
	auto invokeBinaryDunder = [&](const Value &a, const Value &b, const auto &leftOp, const auto &rightOp, const auto &atLine, const auto &atCol) -> bool {
		if (a.type != ValueType::INSTANCE && b.type != ValueType::INSTANCE)
			return false;
		if (binaryDunderSlow(a, b, leftOp, rightOp, atLine, atCol))
			return true;
		refuseOperands(a, b, std::string_view(leftOp), atLine, atCol);
		return false;
	};
	// `a op= b` on an object: the dunder runs to completion; returning nothing keeps the object, anything else replaces it
	auto invokeInplaceDunder = [&](const Value &a, const Value &b, const char *name, int atLine, int atCol, bool unary = false) -> bool {
		if (a.type != ValueType::INSTANCE)
			return false;
		for (auto *c : static_cast<InstanceObject *>(a.ref.get())->klass->mro) {
			auto it = c->methods.find(name);
			if (it == c->methods.end())
				continue;
			std::vector<Value> args;
			if (!unary)
				args.push_back(b);
			Value r = callMethodNested(globals, methodResolver, importResolver, a, c, it->second.func, args, atLine, atCol);
			stack.push_back(r.type == ValueType::NONE || r.type == ValueType::NOTYPE ? a : r);
			return true;
		}
		return false;
	};
	// `x++` / `x--` (statement or inside an expression) on any value: pushes the new value.
	// Objects: __increment__ / __decrement__, else __plus_eq__ / __minus_eq__, else __plus__ / __minus__
	auto incDecValue = [&](const Value &v, bool inc, int atLine, int atCol) {
		Value one = Value::Int(1);
		one.fw = 0x40; // FW_LITERAL: `x++` counts as a literal 1
		if (v.type == ValueType::INSTANCE) {
			if (!invokeInplaceDunder(v, one, inc ? "__increment__" : "__decrement__", atLine, atCol, true) &&
				 !invokeInplaceDunder(v, one, inc ? "__plus_eq__" : "__minus_eq__", atLine, atCol) &&
				 !invokeInplaceDunder(v, one, inc ? "__plus__" : "__minus__", atLine, atCol))
				throw TypeError(string("Unsupported operand type for ") + (inc ? "++" : "--") + ": " + static_cast<InstanceObject *>(v.ref.get())->klass->name, atLine, atCol)
					.help(string("define ") + (inc ? "__increment__" : "__decrement__") + " (or __plus__/__minus__) in the class");
			return;
		}
		try {
			stack.push_back(EvaluateConstBinaryAt(atLine, atCol, inc ? TokenType::PLUS : TokenType::MINUS, v, one));
		} catch (const std::runtime_error &e) {
			throwOpError(e, atLine, atCol);
		}
	};
	// `x is in c` / `x is not in c`: the container's __has__ / __lacks__; whichever is missing derives from the other
	auto containerDunder = [&](const Value &container, const Value &item, const char *primary, const char *other, int atLine, int atCol) -> bool {
		if (container.type != ValueType::INSTANCE)
			return false;
		for (int pass = 0; pass < 2; pass++)
			for (auto *c : static_cast<InstanceObject *>(container.ref.get())->klass->mro) {
				auto it = c->methods.find(pass ? other : primary);
				if (it == c->methods.end())
					continue;
				Value r = callMethodNested(globals, methodResolver, importResolver, container, c, it->second.func, {item}, atLine, atCol);
				stack.push_back(Value::Bool(pass ? !r.isTruthy() : r.isTruthy()));
				return true;
			}
		return false;
	};
	auto unaryDunderSlow = [&](Value a, const string &opName, int atLine, int atCol) -> bool {
		if (a.type == ValueType::INSTANCE) {
			auto *instanceA = static_cast<InstanceObject *>(a.ref.get());
			ClassObject *clsA = instanceA->klass;
			for (auto *ancestor : clsA->mro) {
				if (ancestor->methods.count(opName)) {
					stack.push_back(a);
					Value objVal;
					objVal.type = ValueType::CLASS;
					objVal.ref = std::shared_ptr<HeapObject>(clsA, [](HeapObject *) {});
					stack.push_back(objVal);
					callSynced(ancestor->methods[opName].func, 2, atLine, atCol);
					return true;
				}
			}
		}
		return false;
	};
	auto invokeUnaryDunder = [&](const Value &a, const auto &opName, const auto &atLine, const auto &atCol) -> bool {
		if (a.type != ValueType::INSTANCE)
			return false;
		return unaryDunderSlow(a, opName, atLine, atCol);
	};
	// OP_SHALLOW_COPY and OP_BIND_ALIAS: the value on top becomes the copy that a plain binding keeps (alias: a vector is shared, not copied)
	auto shallowCopyTop = [&](bool alias) {
		{ // a number / bool / None is its own copy: clear the flags in place (no pop, no dunder lookup)
			Value &top = stack.back();
			if ((top.type == ValueType::INT || top.type == ValueType::FLOAT || top.type == ValueType::BOOL || top.type == ValueType::NONE) && !top.ref) {
				top.isConst = top.isLocked = false;
				return;
			}
			if (alias && top.type == ValueType::VECTOR) { // `let v2 := v1`: the same vector, like any other object
				top.isLocked = false;
				return;
			}
		}
		Value v = pop();
		// const-ness belongs to the object, not to the name (ruling D184): a binding or a plain assignment of a const object keeps the object const
		// (no property write, no mutating method) but the variable is rebindable, so the const view travels as `frozen`
		if (v.type == ValueType::INSTANCE && v.isConst) {
			v.isConst = false;
			v.frozen = true;
		}
		// nothing else holds a brand-new object (`let a = Box(1)`): there is nothing to copy
		if (v.type == ValueType::INSTANCE && v.ref.use_count() == 1) {
			v.isLocked = false;
			stack.push_back(std::move(v));
		} else if (!invokeUnaryDunder(v, "__copy__", line, col)) {
			if (v.type == ValueType::INSTANCE ||
				 v.type == ValueType::CLASS ||
				 v.type == ValueType::REFERENCE) {
				// the type lock belongs to the variable the object was read from, not to the object (const does: a const object stays const)
				if (v.type != ValueType::REFERENCE)
					v.isLocked = false;
				stack.push_back(v);
			} else {
				Value res = shallowCopy(v);
				res.isConst = false;
				res.isLocked = false;
				stack.push_back(res);
			}
		}
	};
	// `__ref__` returning the object itself gives no new target: fall back to a plain reference so `@` still writes through
	auto invokeRefHook = [&](Value *ptr, int atLine, int atCol) -> bool {
		Value self = *ptr;
		if (!invokeUnaryDunder(self, "__ref__", atLine, atCol))
			return false;
		if (stack.back().type == self.type && self.ref && stack.back().ref == self.ref) {
			stack.pop_back();
			return false;
		}
		return true;
	};
	// SET_LOCAL's general case: references, const and locked checks (the value stays on the stack)
	auto storeLocal = [&](Value &slotVal) {
		Value newVal = stack.back();
		if (newVal.type == ValueType::REFERENCE) {
			checkRefLoop(newVal, &slotVal, line, col);
			bool wasLocked = slotVal.isLocked;
			pointAgain(slotVal, newVal, line, col);
			slotVal.isLocked = wasLocked;
		} else if (slotVal.type == ValueType::REFERENCE) {
			if (slotVal.isConst)
				throw ConstError("Cannot assign to const reference",
					line, col);
			Value *target = slotVal.get_ptr_safe();
			if (!target)
				throw RuntimeError("Null pointer dereference.", line, col);
			if (target->isConst)
				throw ConstError(
					"Cannot assign to const variable via reference",
					line, col);
			// slotVal.isLocked: a typed reference parameter (`@x: int()`) pins the target's type
			if (slotVal.isLocked && slotVal.fw != FW_REF_BIGINT) { // its own lock speaks; `@x: float` is a declared float: it widens an int
				if (target->type == ValueType::FLOAT && (newVal.type == ValueType::INT || newVal.type == ValueType::BIGINT))
					newVal = Value::Float(newVal.asFloat());
			} else if (!refTakes(slotVal, newVal))
				checkRefWrite(slotVal, newVal, line, col); // first: it may widen an int
			if ((target->isLocked || slotVal.isLocked) && lockForbids(slotVal, *target, newVal)) {
				throw TypeError(
					"Cannot change type of locked variable via reference: it holds " +
						typeSpecName(target->type) + ", got " + typeSpecName(newVal.type),
					line, col);
			}
			newVal.isConst = target->isConst; // flags first: the store may run a __destruct__ that frees the slot (an element of a list it empties)
			newVal.isLocked = target->isLocked;
			*target = std::move(newVal);
		} else {
			if (slotVal.isConst)
				throw ConstError("Cannot assign to const variable",
					line, col);
			if (slotVal.isLocked && slotVal.type != newVal.type && !(slotVal.type == ValueType::BIGINT && newVal.type == ValueType::INT)) {
				if (slotVal.type == ValueType::INT && newVal.type == ValueType::BIGINT)
					throw TypeError("Cannot change type of locked variable (an int() stays an int(); no growing into a BigInt)", line, col);
				throw TypeError(
					"Cannot change type of locked variable: it holds " + typeSpecName(slotVal.type) + ", got " + typeSpecName(newVal.type), line, col);
			}
			bool wasConst = slotVal.isConst;
			bool wasLocked = slotVal.isLocked;
			slotVal = std::move(newVal);
			slotVal.isConst = wasConst;
			slotVal.isLocked = wasLocked;
		}
	};
	// PROTOTYPE: the body of `catch (LangError &)` as a function, so OP_THROW can run it without throwing.
	// Returns when a handler of this run() took the error (ip and frame are set); otherwise the error leaves run().
	// An error no `catch` took goes on from where it happened: the file and the calls it had left when its handler was entered (they are gone from `frames` by then).
	std::weak_ptr<HeapObject> caughtErr; // the last error a handler of this run() took
	std::vector<TraceEntry> caughtTrace;
	bool topRecorded = false; // e.trace already ends with the current frame
	auto recordFrames = [&](std::vector<TraceEntry> &out, size_t last) { // the frames from the top (without it when it is recorded) down to `last`
		for (size_t i = frames.size() - (topRecorded ? 1 : 0); i-- > last;) {
			const CallFrame &f = frames[i];
			Chunk *fc = f.function ? f.function->chunk : &chunk;
			const uint8_t *at = i + 1 == frames.size() ? instrStart : f.ip - 1;
			size_t off = at && fc && at >= fc->code.data() ? (size_t)(at - fc->code.data()) : 0;
			int fl = off < fc->lines.size() ? fc->lines[off] : 0, fcol = off < fc->columns.size() ? fc->columns[off] : 0;
			out.push_back({f.function ? f.function->name : "", fl, fcol, f.function && f.function->module ? f.function->module->file : ""});
		}
		topRecorded = false;
	};
	auto thrownAgain = [&](const Value &v, bool passThrough) { // passThrough: no catch took it; else `throw e` of an error value
		LangError err = buildThrownError(v, line, col, passThrough);
		if (!isCTLE && v.ref && !caughtTrace.empty() && caughtErr.lock() == v.ref) {
			if (passThrough) {
				err.trace = caughtTrace;
				topRecorded = true;
			} else if (err.rethrown)
				err.file = caughtTrace[0].file;
		}
		return err;
	};
	auto handleLangError = [&](LangError &e, bool inCatch) {
			if (e.line == 0) { // thrown by code that does not know the position (Env::set, a stdlib loader): this instruction
				e.line = line;
				e.col = col;
			}
			if (isWarningError(e) && !warningCaught(e)) { // a warning no try catches: shown, and the code after the throw runs
				if (isCTLE)
					{ if (inCatch) throw; else throw e; } // not folded: the real run prints it, once
				topRecorded = false;
				std::cout.flush();
				renderDiagnostic(std::cerr, toDiagnostic(e, true), diagSourceText, diagSourceName);
			} else {
				// the nearest caller with a try handles it: drop the frames of the functions in between
				size_t handlerFrame = frames.size() - 1;
				while (handlerFrame > runBase && frames[handlerFrame].handlerStack.empty())
					handlerFrame--;
				if (frames[handlerFrame].handlerStack.empty()) {
					if (!inCatch)
						throw e; // no handler: the catch around the dispatch loop records the trace and leaves run(), as for any error
					// escaping this run(): record the calls it passes through (innermost first) for the traceback
					if (!isCTLE) {
						recordFrames(e.trace, runBase);
						if (e.file.empty() && !e.trace.empty())
							e.file = e.trace[0].file;
						if (g_concMergeUnwound && runBase == 0 && taskCtx().activeVMs.size() == 1) { // it leaves the program or the task: its scopes end here, so that the errors of their tasks join it as they do in front of a handler (without tasks the objects live until the sweep at the end, newest first)
							stackLife->kill(0);
							g_hot.unwinding++;
							while (!stack.empty())
								stack.pop_back();
							g_hot.unwinding--;
							const std::string file = e.file;
							mergeUnwound(e);
							if (e.file.empty())
								e.file = file;
						}
					}
					{ if (inCatch) throw; else throw e; }
				}
				std::vector<TraceEntry> left = std::move(e.trace);
				if (!isCTLE)
					recordFrames(left, handlerFrame);
				size_t switched = 0; // frames dropped here that had switched globals: the outermost one's caller is where the handler runs
				for (size_t i = frames.size(); i-- > handlerFrame + 1;)
					switched += frames[i].switchedGlobals;
				if (switched) {
					globals = std::move(globalsStack[globalsStack.size() - switched]);
					globalsStack.resize(globalsStack.size() - switched);
				}
				frames.resize(handlerFrame + 1);
				frame = &frames.back();
				ExceptionHandler h = frame->handlerStack.back();
				frame->handlerStack.pop_back();
				stackLife->kill(h.stackDepth);
				g_hot.unwinding++;
				while ((int)stack.size() > h.stackDepth)
					stack.pop_back();
				g_hot.unwinding--;
				g_hot.shielded = g_hot.shieldBefore = h.shielded; // the cleanup bodies that the error has left are over (the handler of a cancellation gets its own shield below)
				mergeUnwound(e); // tasks of the dropped scopes that failed: one AggregateError holds the error and theirs
				if (e.line == 0) left.clear(); // that error happened at the exit of the scope, not where the first one was thrown
				Value errVal = errorInstance(e); // what `catch ... as name` binds
				caughtErr = errVal.ref;
				caughtTrace = std::move(left);
				if (h.catchAddress != -1) {
					stack.push_back(errVal);
					Chunk *here =
						frame->function ? frame->function->chunk : &chunk;
					ip = here->code.data() + h.catchAddress;
				} else if (h.finallyAddress != -1) {
					pendingError = std::move(errVal);
					isHandlingError = true;
					Chunk *here =
						frame->function ? frame->function->chunk : &chunk;
					ip = here->code.data() + h.finallyAddress;
				} else {
					{ if (inCatch) throw; else throw e; }
				}
			}
	};
	while (true) {
		currentChunk = frame->function ? frame->function->chunk : &chunk;
		try {
			OpCode instruction;
#ifdef USE_COMPUTED_GOTOS
		dispatch_scoped: // a plain goto runs the destructors of the locals it leaves; `goto *table[..]` does not
			DISPATCH();
#else
		loop_start:
			if (g_hot.gcAllocCount > 50000 && !g_vmGcOff && taskCtx().activeVMs.size() == 1 && (!g_concGcSafe || g_concGcSafe()) && !isCTLE) {  // GC only in the outermost VM: nested VMs (native callbacks) hold unrooted temporaries
				gc_collect();
			}
			currentChunk = frame->function ? frame->function->chunk : &chunk;
			RUN_DEBUGGER();
			instrStart = ip;
			instruction = static_cast<OpCode>(*ip++);
		wide_redispatch:
			switch (instruction)
#endif
			{
				OP(OP_REPL_PRINT) : {
					{
						Value v = pop();
						// print(...) and other calls with no result show nothing; strings show with quotes
						if (printOutput && v.type != ValueType::NOTYPE && v.type != ValueType::NONE) {
							std::cout << "-> " << replRepr(v) << "\n";
						}
					}
					DISPATCH();
				}
				OP(OP_CLASS) : {
					{
						uint8_t parentCount = *ip++;
						Value nameVal = pop();
						if (nameVal.type != ValueType::STRING)
							throw InternalError("CLASS needs the class name (a string) on the stack, got " + string(typeName(nameVal.type)), line, col);
						string name = nameVal.asString();
						Value classVal = Value::Class(name);
						auto *newClassObj =
							static_cast<ClassObject *>(classVal.ref.get());
						for (int i = 0; i < parentCount; i++) {
							Value pVal = pop();
							if (pVal.type != ValueType::CLASS)
								throw TypeError("Superclass of '" + name + "' must be a class, got " + valueToString(pVal), line, col)
									.help("`inherits` takes class names");
							newClassObj->parents.push_back(pVal);
						}
						std::reverse(newClassObj->parents.begin(),
							newClassObj->parents.end());
						if (!newClassObj->computeMRO()) {
							string names;
							for (auto &pv : newClassObj->parents)
								names += (names.empty() ? "" : ", ") + static_cast<ClassObject *>(pv.ref.get())->name;
							throw TypeError("Cannot create class '" + name + "': inconsistent method resolution order for its parents (" + names + ")", line, col)
								.help("list the more specific class first: `inherits Child, Parent`, not `inherits Parent, Child`");
						}
						for (auto *anc : newClassObj->mro) {
							if (anc != newClassObj && (anc->hasFieldInit || anc->inheritsFieldInit))
								newClassObj->inheritsFieldInit = true;
							if (anc->isErrorClass)
								newClassObj->isErrorClass = true;
						}
						stack.push_back(classVal);
					}
					DISPATCH();
				}
				OP(OP_SUPER) : {
					{
						Value self = stack[frame->basePointer];
						Value objSlot = stack[frame->basePointer + 1];
						if (self.type != ValueType::INSTANCE && objSlot.type != ValueType::CLASS) // a class-level call has no instance: super() starts from the class it was called on
							throw RuntimeError("super() must be called inside a method",
								line, col);
						FunctionObject *currentFunc = frame->function;
						if (!currentFunc || !currentFunc->owner) {
							throw RuntimeError(
								"super() used in a function that is not a method.",
								line, col);
						}
						ClassObject *definingClass = currentFunc->owner;
						ClassObject *trueClass = self.type == ValueType::INSTANCE ? static_cast<InstanceObject *>(self.ref.get())->klass : static_cast<ClassObject *>(objSlot.ref.get());
						ClassObject *superTarget = nullptr;
						bool foundDefining = false;
						for (auto *ancestor : trueClass->mro) {
							if (foundDefining) {
								superTarget = ancestor;
								break;
							}
							if (ancestor == definingClass)
								foundDefining = true;
						}
						if (!superTarget)
							throw RuntimeError(
								"super(): No superclass found (reached top of MRO).",
								line, col);
						Value v;
						v.type = ValueType::SUPER;
						v.ref = make_shared<SuperObject>(self, superTarget, trueClass);
						stack.push_back(v);
					}
					DISPATCH();
				}
				OP(OP_METHOD) : {
					{
						uint8_t accessByte = *ip++;
						AccessLevel access = (AccessLevel)accessByte;
						Value funcVal = pop();
						Value classVal = stack.back();
						if (classVal.type != ValueType::CLASS)
							throw RuntimeError("Cannot define method on non-class",
								line, col);
						if (funcVal.type != ValueType::FUNCTION)
							throw RuntimeError("A method must be a function", line, col);
						auto *cls = static_cast<ClassObject *>(classVal.ref.get());
						auto *func = static_cast<FunctionObject *>(funcVal.ref.get());
						func->owner = cls;
						g_classEpoch++; // inline attribute caches of every site are stale now
						if (func->name.compare(0, 2, "__") == 0 && func->name != "__construct__" && func->name != "__fields__")
							g_userHooks = true;
						if (isReflectionName(func->name) || func->name == "__super__")
							throw NameError("'" + func->name + "' is a reserved name (it reads the class's reflection property) and cannot be a method of '" + cls->name + "'", line, col);
						if (cls->methods.count(func->name) && cls->methods[func->name].func.type != ValueType::NATIVE_FUNCTION) { // same parameter list twice: say so now, not at the first call
							auto sameSig = [&](const Value &o) {
								if (o.type != ValueType::FUNCTION)
									return false;
								auto &a = static_cast<FunctionObject *>(o.ref.get())->params;
								auto &b = func->params;
								if (a.size() != b.size())
									return false;
								for (size_t k = 0; k < a.size(); k++)
									if (a[k].type != b[k].type || a[k].isVariadic != b[k].isVariadic || a[k].isKwargs != b[k].isKwargs ||
										 (a[k].spec ? a[k].spec->str() : "") != (b[k].spec ? b[k].spec->str() : ""))
										return false;
								return true;
							};
							const Value &existing = cls->methods[func->name].func;
							bool dup = sameSig(existing);
							if (existing.type == ValueType::OVERLOAD)
								for (auto &o : static_cast<OverloadObject *>(existing.ref.get())->overloads)
									dup = dup || sameSig(o);
							if (dup)
								throw NameError("Method '" + func->name + "' of '" + cls->name + "' is already defined with the same parameters", line, col);
						}
						if (func->name == "__fields__")
							cls->hasFieldInit = true;
						if (cls->methods.count(func->name)) {
							Value existing = cls->methods[func->name].func;
							if (existing.type == ValueType::FUNCTION || existing.type == ValueType::NATIVE_FUNCTION) {
								auto ovObj = std::make_shared<OverloadObject>(existing);
								ovObj->overloads.push_back(funcVal);
								Value ovVal;
								ovVal.type = ValueType::OVERLOAD;
								ovVal.ref = ovObj;
								cls->methods[func->name] = {ovVal, access};
							} else if (existing.type == ValueType::OVERLOAD) {
								auto *ovObj = static_cast<OverloadObject *>(existing.ref.get());
								ovObj->overloads.push_back(funcVal);
								ovObj->signatureCache.clear();
							} else {
								cls->methods[func->name] = {funcVal, access};
							}
						} else {
							cls->methods[func->name] = {funcVal, access};
						}
					}
					DISPATCH();
				}
				OP(OP_GET_PROPERTY) : {
					{
						size_t nameIdx = wideName(ip);
						const string &name = currentChunk->constants[nameIdx].asString();
						Value obj = pop();
						// a property read off a const object is const too (same frame: not a getter call)
						const bool objConst = isConstView(obj);
						const size_t depthBefore = frames.size(), spBefore = stack.size();
						Value reflected;
						bool userDefined = false;
						if (name[0] == '_' && name == "__super__") { // the first parent of the class of the object
							Value target = obj;
							while (target.type == ValueType::REFERENCE && target.get_ptr_safe())
								target = *target.get_ptr_safe();
							ClassObject *rc = target.type == ValueType::INSTANCE ? static_cast<InstanceObject *>(target.ref.get())->klass : target.type == ValueType::CLASS ? static_cast<ClassObject *>(target.ref.get()) : nullptr;
							if (!rc)
								throw AttributeError("Only classes and objects have '__super__'", line, col)
									.help("a method reached through __super__ runs on the class, so its `self` is None; call the parent's method with `super().name()` instead");
							// inside a method `self.__super__` is lexical: the parent of the class that wrote the running method (`super()` does the same);
							// anywhere else it is the parent of the object's real class
							if (frame->function && frame->function->owner && target.type == ValueType::INSTANCE) {
								const Value &selfv = stack[frame->basePointer];
								if (selfv.type == ValueType::INSTANCE && selfv.ref.get() == target.ref.get())
									rc = frame->function->owner;
							}
							ClassObject *parent = rc->mro.size() > 1 ? rc->mro[1] : nullptr;
							if (!parent)
								throw AttributeError("Class '" + rc->name + "' has no parent class", line, col)
									.help("__super__ is the next class in the MRO; the root class has none");
							Value pv;
							pv.type = ValueType::CLASS;
							pv.ref = std::shared_ptr<HeapObject>(parent, [](HeapObject *) {});
							push(pv);
							DISPATCH_SCOPED();
						}
						if (name[0] == '_' && isReflectionName(name)) {
							Value target = obj;
							while (target.type == ValueType::REFERENCE && target.get_ptr_safe())
								target = *target.get_ptr_safe();
							ClassObject *rc = target.type == ValueType::INSTANCE ? static_cast<InstanceObject *>(target.ref.get())->klass : target.type == ValueType::CLASS ? static_cast<ClassObject *>(target.ref.get()) : nullptr;
							if (!rc)
								throw AttributeError("Only classes and objects have '" + name + "'", line, col)
									.help("it is a reflection property of a class or an instance");
							userDefined = target.type == ValueType::INSTANCE && static_cast<InstanceObject *>(target.ref.get())->fields.count(name);
							for (auto *c : rc->mro)
								userDefined = userDefined || c->methods.count(name) || c->staticFields.count(name);
							if (!userDefined && reflectProperty(obj, name, reflected)) { // a member of that name in the class shadows the built-in view
								push(reflected);
								DISPATCH_SCOPED();
							}
						}
						if (!userDefined && name[0] == '_' && (name == "__mro__" || name == "__var_count__" || name == "__var_names__" ||
							 name == "__function_count__" || name == "__var_reverse_pairs__" ||
							 name == "__all_count__" || name == "__all_names__" || name == "__var_values__" || name == "__var_pairs__" ||
							 name == "__ordered_var_names__" || name == "__ordered_var_pairs__")) {
							ClassObject *cls = nullptr;
							InstanceObject *inst = nullptr;
							if (obj.type == ValueType::INSTANCE) {
								inst = static_cast<InstanceObject *>(obj.ref.get());
								cls = inst->klass;
							} else if (obj.type == ValueType::CLASS) {
								cls = static_cast<ClassObject *>(obj.ref.get());
							}
							if (name == "__mro__") {
								auto mroList = std::make_shared<ListObject>();
								if (cls) {
									for (auto *ancestor : cls->mro) {
										mroList->elements.push_back(Value::String(ancestor->name));
									}
								}
								stack.push_back(Value::List(mroList->elements));
							} else {
								// __ordered_var_names__ / __ordered_var_pairs__: the same views in declaration order (base classes first)
								bool ordered = name.compare(0, 10, "__ordered_") == 0;
								string kind = ordered ? "__" + name.substr(10) : name;
								bool wantsNames = (kind.find("_names__") != string::npos);
								bool wantsValues = (kind.find("_values__") != string::npos);
								bool wantsPairs = (kind.find("_pairs__") != string::npos);
								bool wantsReverse = (kind.find("_reverse_") != string::npos);
								bool wantsVars = (kind.find("__var_") != string::npos || kind.find("__all_") != string::npos);
								bool wantsFuncs = (kind.find("__function_") != string::npos || kind.find("__all_") != string::npos);
								std::vector<std::pair<string, Value>> orderedItems; // public variables in declaration order
								std::unordered_set<std::string> seen;
								auto nameList = std::make_shared<SetObject>();
								auto valueList = std::make_shared<SetObject>();
								auto pairDict = std::make_shared<DictObject>();
								auto addName = [&](const std::string &n) {
									if (seen.insert(n).second && wantsNames) {
										if (ordered)
											orderedItems.push_back({n, Value()});
										nameList->elements.insert(Value::String(n));
									}
								};
								std::vector<Value> valueItems; // a list: two fields with equal values both show
								auto addVal = [&](const Value &n) {
									if (wantsValues)
										valueItems.push_back(n);
								};
								auto addPair = [&](const std::string &n, const Value &v) {
									if (seen.insert(n).second && wantsPairs) {
										if (ordered)
											orderedItems.push_back({n, v});
										pairDict->items[Value::String(n)] = v;
									}
								};
								auto addReversePair = [&](const std::string &n, const Value &v) {
									if (seen.insert(n).second && wantsPairs && wantsReverse) { // equal values: the last name wins, like a dict literal
										pairDict->items[v] = Value::String(n);
									}
								};
								if (cls) {
									if (wantsVars) {
										if (inst) {
											for (const auto &pair : orderedFields(inst)) {
												AccessLevel acc = AccessLevel::PUBLIC; // the nearest class that declares the field, like __variable_names__
												for (auto *c : cls->mro)
													if (auto fa = c->fieldAccess.find(pair.first); fa != c->fieldAccess.end()) {
														acc = fa->second;
														break;
													}
												if (acc == AccessLevel::PUBLIC) {
													if (wantsValues) {
														addVal(pair.second);
													} else if (wantsPairs) {
														if (wantsReverse)
															addReversePair(pair.first, pair.second);
														else
															addPair(pair.first, pair.second);
													} else {
														addName(pair.first);
													}
												}
											}
										}
										for (auto *ancestor : cls->mro) {
											std::vector<const std::pair<const string, Value> *> sf; // class fields: sorted by name (no declaration order is kept)
											sf.reserve(ancestor->staticFields.size());
											for (auto &pair : ancestor->staticFields)
												sf.push_back(&pair);
											if (ordered)
												std::sort(sf.begin(), sf.end(), [](auto *a, auto *b) { return a->first < b->first; });
											for (const auto *pairPtr : sf) {
												const auto &pair = *pairPtr;
												AccessLevel acc = ancestor->fieldAccess.count(pair.first) ? ancestor->fieldAccess[pair.first] : AccessLevel::PUBLIC;
												if (acc == AccessLevel::PUBLIC) {
													if (wantsValues) {
														addVal(pair.second);
													} else if (wantsPairs) {
														if (wantsReverse)
															addReversePair(pair.first, pair.second);
														else
															addPair(pair.first, pair.second);
													} else {
														addName(pair.first);
													}
												}
											}
										}
									}
									if (wantsFuncs) {
										for (auto *ancestor : cls->mro) {
											for (const auto &pair : ancestor->methods) {
												if (pair.second.access == AccessLevel::PUBLIC) {
													addName(pair.first);
												}
											}
										}
									}
								}
								if (ordered && wantsNames) {
									std::vector<Value> items;
									items.reserve(orderedItems.size());
									for (auto &kv : orderedItems)
										items.push_back(Value::String(kv.first));
									stack.push_back(Value::List(items));
								} else if (ordered && wantsPairs) {
									ValueMap m;
									for (auto &kv : orderedItems)
										m[Value::String(kv.first)] = kv.second;
									stack.push_back(Value::Dict(m));
								} else if (wantsNames) {
									stack.push_back(Value::Set(nameList->elements));
								} else if (wantsValues) {
									stack.push_back(Value::List(valueItems));
								} else if (wantsPairs) {
									stack.push_back(Value::Dict(pairDict->items));
								} else {
									stack.push_back(Value::Int(seen.size()));
								}
							}
						} else {
							std::shared_ptr<HeapObject> lifeline = obj.ref;
							if (obj.type == ValueType::REFERENCE) {
								if (obj.get_ptr_safe() == nullptr) {
									throw RuntimeError("Null pointer dereference.", line, col);
								}
								obj = *(obj.get_ptr_safe());
								if (obj.type == ValueType::INSTANCE)
									lifeline = obj.ref;
							}
							if (obj.type == ValueType::INSTANCE) {
								auto *instance =
									static_cast<InstanceObject *>(obj.ref.get());
								{
									auto &slot = attrCacheOf(nameIdx).get;
									ClassObject *callerCls = frame->function ? frame->function->owner : nullptr;
									if (slot.cls != instance->klass || slot.epoch != g_classEpoch || slot.caller != callerCls) {
										checkFieldAccess(instance->klass, name, line, col); // throws: nothing is cached
										slot.cls = instance->klass;
										slot.caller = callerCls;
										slot.epoch = g_classEpoch;
									}
								}
								auto fieldIt = instance->fields.find(name);
								if (fieldIt != instance->fields.end())
									stack.push_back(weakResolve(fieldIt->second));
								else {
									ClassObject *cls = instance->klass;
									bool found = false;
									for (auto *ancestor : cls->mro) {
										if (ancestor->methods.count(name)) {
											auto &mi = ancestor->methods[name];
											if (mi.access != AccessLevel::PUBLIC && !memberAllowed(mi.access, ancestor, &name))
												throw AccessError("Cannot access " + string(mi.access == AccessLevel::PRIVATE ? "private" : "protected") + " method '" + name + "' of '" + ancestor->name + "'", line, col);
											stack.push_back(bindMethod(obj, ancestor, mi.func));
											found = true;
											break;
										}
										if (ancestor->staticFields.count(name)) {
											stack.push_back(ancestor->staticFields[name]);
											borrowedStr = stack.back().ref.get(); // a store makes an own field: `+=` must not append to the class's string
											found = true;
											break;
										}
									}
									if (!found)
										throw noAttribute("Instance of '" + cls->name + "'", name, cls, static_cast<InstanceObject *>(obj.ref.get()), line, col);
								}
							} else if (obj.type == ValueType::CLASS) {
								auto *cls = static_cast<ClassObject *>(obj.ref.get());
								bool found = false;
								checkFieldAccess(cls, name, line, col);
								for (auto *ancestor : cls->mro) {
									if (ancestor->staticFields.count(name)) {
										stack.push_back(ancestor->staticFields[name]);
										if (ancestor != cls)
											borrowedStr = stack.back().ref.get(); // a store makes an own slot: `+=` must not append to the parent's string
										found = true;
										break;
									}
									if (ancestor->methods.count(name)) {
										auto &mi = ancestor->methods[name];
										if (mi.access != AccessLevel::PUBLIC && !memberAllowed(mi.access, ancestor, &name))
											throw AccessError("Cannot access " + string(mi.access == AccessLevel::PRIVATE ? "private" : "protected") + " method '" + name + "' of '" + ancestor->name + "'", line, col);
										stack.push_back(mi.func);
										found = true;
										break;
									}
								}
								if (!found)
									throw noAttribute("Class '" + cls->name + "'", name, cls, nullptr, line, col);
							} else if (obj.type == ValueType::NONE || obj.type == ValueType::NOTYPE) {
								throw AttributeError("Cannot read property '" + name + "' of " + (obj.type == ValueType::NONE ? "None" : "an empty value"), line, col)
									.help("if `self` is None, an instance method was called on the class (Cls.method()) instead of on an object");
							} else {
								bool foundItem = false;
								if (obj.type == ValueType::DICT) {
									auto *dictObj = static_cast<DictObject *>(obj.ref.get());
									Value key = Value::String(name);
									if (dictObj->items.count(key)) {
										dictObj->refreshModule(key);
										stack.push_back(dictObj->items[key]);
										foundItem = true;
									}
								}

								if (!foundItem)
									checkPrivateModuleMember(obj, name, line, col);
								if (!foundItem && (obj.type == ValueType::INT || obj.type == ValueType::FLOAT || obj.type == ValueType::BOOL || obj.type == ValueType::BIGINT) &&
									 name != "base" && name != "adress") { // numbers have no fields and only these two methods
									LangError err = AttributeError(string(typeName(obj.type)) + "() has no attribute '" + name + "'", line, col);
									string guess = closestMatch(name, {"base", "adress"});
									if (!guess.empty())
										err.help("did you mean '" + guess + "'?");
									else
										err.help("numbers have no fields; methods are called with parentheses, e.g. n.clamp(1, 3) (see the int/float method list in the docs)");
									throw err;
								}
								if (!foundItem && (obj.type == ValueType::FUNCTION || obj.type == ValueType::NATIVE_FUNCTION || obj.type == ValueType::OVERLOAD ||
														  ((obj.type == ValueType::LIST || obj.type == ValueType::TUPLE || obj.type == ValueType::SET ||
															 obj.type == ValueType::DICT || obj.type == ValueType::STRING || obj.type == ValueType::RANGE ||
															 obj.type == ValueType::FILE || obj.type == ValueType::VECTOR || obj.type == ValueType::BYTES) &&
															!isMethodName(name))))
									throw AttributeError(string(obj.type == ValueType::OVERLOAD ? "function" : typeName(obj.type)) + "() has no attribute '" + name + "'", line, col)
										.help("methods are called with parentheses, e.g. xs.sort()");
								if (!foundItem) {
									Value boundObj = obj;
									std::string boundName = name;
									auto *vm = this;
									auto boundFunc = [boundObj, boundName, vm](const std::vector<Value> &args, int l, int c) -> Value {
										std::vector<ValueExpr *> dummyArgs(args.size());
										for (size_t i = 0; i < args.size(); i++) {
											dummyArgs[i] = new ValueExpr(args[i]);
										}
										ValueExpr *dummyObject = new ValueExpr(boundObj);
										std::vector<Expr *> exprArgs(dummyArgs.begin(), dummyArgs.end());
										MethodCallExpr mockAST(dummyObject, boundName, exprArgs);
										mockAST.line = l;
										mockAST.col = c;

										if (!vm->methodResolver) {
											delete dummyObject;
											for (auto *a : dummyArgs)
												delete a;
											throw EnvironmentError("VM methodResolver bridge not initialized.", l, c);
										}

										Value result;
										try {
											result = vm->methodResolver(&mockAST);
										} catch (...) {
											delete dummyObject;
											for (auto *a : dummyArgs)
												delete a;
											throw;
										}

										delete dummyObject;
										for (auto *a : dummyArgs)
											delete a;
										return result;
									};
									Value bound = Value::Native(boundFunc);
									static_cast<NativeFunctionObject *>(bound.ref.get())->held = {boundObj};
									stack.push_back(bound);
								}
							}
						}
						if (objConst && frames.size() == depthBefore && stack.size() == spBefore + 1)
							stack.back().isConst = true;
					}
					DISPATCH();
				}
				OP(OP_REF_PROPERTY) : {
					{
						size_t nameIdx = wideName(ip);
						string name = currentChunk->constants[nameIdx].asString();
						const bool mustExist = !name.empty() && name[0] == '\x01'; // `delete obj.f` marks the name
						if (mustExist)
							name.erase(0, 1);
						Value obj = pop();
						const bool refConst = isConstView(obj);
						std::shared_ptr<HeapObject> lifeline = obj.ref;
						if (obj.type == ValueType::REFERENCE) {
							if (obj.get_ptr_safe() == nullptr) {
								throw RuntimeError("Null pointer dereference.", line, col);
							}
							obj = *(obj.get_ptr_safe());
							if (obj.type == ValueType::INSTANCE)
								lifeline = obj.ref;
						}
						if (obj.type == ValueType::INSTANCE) {
							auto *instance = static_cast<InstanceObject *>(obj.ref.get());
							checkFieldAccess(instance->klass, name, line, col);
							if (instance->fields.find(name) == instance->fields.end()) {
								if (mustExist)
									throw AttributeError("Cannot delete '" + name + "': " + instance->klass->name + " has no field '" + name + "'", line, col);
								instance->fields[name] = Value::None();
							}
							if (!mustExist && instance->fields[name].type == ValueType::INSTANCE && invokeRefHook(&instance->fields[name], line, col)) {
								// `@o.f` of an object with __ref__: the hook's result is bound (ruling 3, 2026-12-14)
							} else
								stack.push_back(Value::FromExisting(std::make_shared<PropRefObject>(std::static_pointer_cast<InstanceObject>(obj.ref), name), ValueType::REFERENCE));
						} else if (obj.type == ValueType::CLASS) {
							auto *cls = static_cast<ClassObject *>(obj.ref.get());
							checkFieldAccess(cls, name, line, col);
							Value *ptr = &cls->staticFields[name];
							stack.push_back(Value::Reference(ptr, obj.ref));
						} else if (obj.type == ValueType::DICT) {
							Value key = Value::String(name);
							stack.push_back(Value::FromExisting(std::make_shared<DictRefObject>(std::static_pointer_cast<DictObject>(obj.ref), key), ValueType::REFERENCE));
						} else {
							throw TypeError("Cannot take reference of property on non-object", line, col);
						}
						if (refConst && !stack.empty())
							constPlace(stack.back(), true);
					}
					DISPATCH();
				}
				OP(OP_SET_PROPERTY) : {
					{
						size_t nameIdx = wideName(ip);
						const string &name = currentChunk->constants[nameIdx].asString();
						uint8_t accessByte = *ip++;
						// low 2 bits: access; 4 const, 8 `:=` / typed; 16: a `let` declaration (else a plain assignment)
						AccessLevel access = (AccessLevel)(accessByte & 3);
						const bool isDecl = accessByte & 16;
						Value val = pop();
						Value obj = pop();
						if (isConstView(obj))
							throw ConstError("Cannot change property '" + name + "' of a const object", line, col);
						if (val.type == ValueType::INSTANCE)
							bindCopyHook(val, line, col); // a field store runs __copy__ (ruling 3)
						if (isDecl) {
							if (val.type == ValueType::INSTANCE && val.isConst && !(accessByte & 4))
								val.frozen = true; // `let self.b = b` with a const object: the field is not const, the object stays so (like `let x = constParam`)
							val.isConst = accessByte & 4;
							val.isLocked = accessByte & 8;
						}
						std::shared_ptr<HeapObject> lifeline = obj.ref;
						if (obj.type == ValueType::REFERENCE) {
							if (obj.get_ptr_safe() == nullptr) {
								throw RuntimeError("Null pointer dereference.", line, col);
							}
							obj = *(obj.get_ptr_safe());
							if (obj.type == ValueType::INSTANCE)
								lifeline = obj.ref;
						}
						if (obj.type == ValueType::INSTANCE) {
							do { // (break: the cached fast store below)
							auto *instance = static_cast<InstanceObject *>(obj.ref.get());
							if (name[0] == '_' && (isReflectionName(name) || name == "__super__"))
								throw NameError("'" + name + "' is a reserved name (it reads the reflection property) and cannot be a field of '" + instance->klass->name + "'", line, col);
							auto &slot = attrCacheOf(nameIdx).set;
							ClassObject *callerCls = frame->function ? frame->function->owner : nullptr;
							auto &dslot = attrCacheOf(nameIdx).decl;
							if (isDecl && dslot.site == ip && dslot.cls == instance->klass && dslot.epoch == g_classEpoch && dslot.caller == callerCls && val.type != ValueType::REFERENCE && !(dslot.flags & 4)) {
								storeField(instance->fields[name], std::move(val)); // the class knows this declaration: nothing about it has changed
								break;
							}
							const bool cached = slot.cls == instance->klass && slot.epoch == g_classEpoch && slot.caller == callerCls;
							if (!cached)
								checkFieldAccess(instance->klass, name, line, col);
							if (!isDecl && instance->fields.find(name) == instance->fields.end()) {
								// ruling 6 (2026-12-14): a static class field written through an instance is the class-wide field (no instance attribute)
								ClassObject *owner = nullptr;
								for (auto *anc : instance->klass->mro)
									if (anc->staticFields.count(name)) {
										owner = anc;
										break;
									}
								if (owner) {
									Value &cur = owner->staticFields[name];
									if (owner->mro.size() > 1 && classIsA(owner, "Enum"))
										throw ConstError("Cannot change member '" + name + "' of enum '" + owner->name + "'", line, col).help("declare every member inside the enum body");
									if (cur.isConst)
										throw ConstError("Cannot assign to const field '" + owner->name + "." + name + "'", line, col);
									checkFieldWrite(owner, name, &cur, val, owner->name + "." + name, line, col);
									if (auto sp = fieldSpecOf(owner, name))
										enforceType(val, sp, "field '" + owner->name + "." + name + "'", line, col);
									storeField(owner->staticFields[name], std::move(val));
									break;
								}
							}
							if (!isDecl && cached && slot.flags == 0 && !slot.hasSpec && !(accessByte & 8) && val.type != ValueType::REFERENCE) {
								// plain store over an existing field of the same type: no const, lock or declared-type rule can fire
								auto old = instance->fields.find(name);
								if (old != instance->fields.end() && old->second.type == val.type) {
									val.isLocked = old->second.isLocked;
									storeField(old->second, std::move(val));
									break;
								}
							}
							if (!isDecl && !cached) {
								slot.cls = instance->klass;
								slot.caller = callerCls;
								slot.epoch = g_classEpoch;
								slot.flags = fieldFlagsOf(instance->klass, name);
								slot.hasSpec = fieldSpecOf(instance->klass, name) != nullptr;
							}
							if (isDecl) { // the declaring class fixes access, const and lock; later assignments never change them
								ClassObject *declCls = frame->function && frame->function->owner ? frame->function->owner : instance->klass;
								if (!declCls->fieldAccess.count(name)) { // access is fixed by the first declaration; a later untagged `let self.x` keeps it
									declCls->fieldAccess[name] = access;
									declCls->fieldOrder.push_back(name);
									g_classEpoch++;
								}
								{
									uint8_t newFlags = (accessByte & 4 ? 1 : 0) | (accessByte & 8 ? 2 : 0) | (accessByte & 32 ? 4 : 0);
									auto fl = declCls->fieldFlags.find(name);
									if (fl == declCls->fieldFlags.end() || fl->second != newFlags) {
										declCls->fieldFlags[name] = newFlags;
										g_classEpoch++;
									}
								}
								if (auto sp = declSpec(name)) {
									auto &known = declCls->fieldSpecs[name];
									if (known != sp) {
										known = sp;
										g_classEpoch++;
									}
								} else if (declCls->fieldSpecs.erase(name))
									g_classEpoch++;
								dslot.site = ip;
								dslot.cls = instance->klass;
								dslot.caller = callerCls;
								dslot.epoch = g_classEpoch;
								dslot.flags = fieldFlagsOf(instance->klass, name);
							} else {
								auto old = instance->fields.find(name);
								if (old == instance->fields.end() && instance->klass->mro.size() > 1 && !(frame->function && frame->function->owner) && classIsA(instance->klass, "Enum"))
									throw ConstError(std::string(instance->klass->staticFields.count(name) ? "Cannot change member '" : "Cannot add member '") + name + (instance->klass->staticFields.count(name) ? "' of enum '" : "' to enum '") + instance->klass->name + "'", line, col)
										.help("declare every member inside the enum body");
								checkFieldWrite(instance->klass, name, old == instance->fields.end() ? nullptr : &old->second, val, name, line, col);
								if (auto sp = fieldSpecOf(instance->klass, name))
									enforceType(val, sp, "field '" + name + "'", line, col);
								// the Error constructor insists on an int code; keep code/line/col ints afterwards too
								if (old != instance->fields.end() && old->second.type == ValueType::INT && val.type != ValueType::INT && (name == "code" || name == "line" || name == "col") && classIsA(instance->klass, "Error"))
									throw TypeError("an error's " + name + " must be an int, got " + valueToString(val), line, col);
								// `a.x := v` locks this field's type; a plain store keeps the field's lock (never the lock of the variable the value came from)
								if (val.type != ValueType::REFERENCE || (accessByte & 8) || (old != instance->fields.end() && old->second.isLocked))
									val.isLocked = (accessByte & 8) || (old != instance->fields.end() && old->second.isLocked);
							}
							if (val.type == ValueType::REFERENCE)
								checkRefLoop(val, &instance->fields[name], line, col);
							if (val.type == ValueType::INSTANCE && (fieldFlagsOf(instance->klass, name) & 4))
								val = weakValue(val.ref); // a weak field: the object is not kept alive by it
							storeField(instance->fields[name], std::move(val));
							} while (false);
						} else if (obj.type == ValueType::CLASS) {
							auto *cls = static_cast<ClassObject *>(obj.ref.get());
							if (name[0] == '_' && (isReflectionName(name) || name == "__super__"))
								throw NameError("'" + name + "' is a reserved name (it reads the reflection property) and cannot be a field of '" + cls->name + "'", line, col);
							auto old = cls->staticFields.find(name);
							if (old != cls->staticFields.end() && old->second.isConst)
								throw ConstError("Cannot assign to const field '" + cls->name + "." + name + "'", line, col);
							if (isDecl || old == cls->staticFields.end())
								g_classEpoch++;
							if (isDecl) {
								cls->fieldAccess[name] = access;
								cls->fieldFlags[name] = (accessByte & 4 ? 1 : 0) | (accessByte & 8 ? 2 : 0);
								if (auto sp = declSpec(name))
									cls->fieldSpecs[name] = sp;
								else
									cls->fieldSpecs.erase(name);
							} else {
								if (old == cls->staticFields.end() && cls->mro.size() > 1 && classIsA(cls, "Enum"))
									throw ConstError("Cannot add member '" + name + "' to enum '" + cls->name + "'", line, col)
										.help("declare every member inside the enum body");
								checkFieldAccess(cls, name, line, col);
								checkFieldWrite(cls, name, old == cls->staticFields.end() ? nullptr : &old->second, val, cls->name + "." + name, line, col);
								if (auto sp = fieldSpecOf(cls, name))
									enforceType(val, sp, "field '" + cls->name + "." + name + "'", line, col);
							}
							storeField(cls->staticFields[name], std::move(val));
						} else if (obj.type == ValueType::DICT) {
							auto *dictObj = static_cast<DictObject *>(obj.ref.get());
							Value key = Value::String(name);
							dictObj->items[key] = val;
						} else
							throw AttributeError("Cannot set property on non-object",
								line, col);
						stack.emplace_back().type = ValueType::NONE; // the statement pops it (val has moved into the field)
					}
					DISPATCH();
				}
				OP(OP_INC_PROPERTY) : {
					{
						size_t nameIdx = wideName(ip);
						string name = currentChunk->constants[nameIdx].asString();
						uint8_t isInc = *ip++;
						uint8_t isPrefix = *ip++;

						Value obj = pop();
						if (isConstView(obj))
							throw ConstError("Cannot change property '" + name + "' of a const object", line, col);
						std::shared_ptr<HeapObject> lifeline = obj.ref;
						if (obj.type == ValueType::REFERENCE) {
							if (obj.get_ptr_safe() == nullptr)
								throw RuntimeError("Null pointer dereference.", line, col);
							obj = *(obj.get_ptr_safe());
							if (obj.type == ValueType::INSTANCE)
								lifeline = obj.ref;
						}

						Value oldVal;
						ClassObject *staticOwner = nullptr; // `C.count++`, or `self.count++` for a class field: the class-wide field changes, as with `+= 1`
						if (obj.type == ValueType::CLASS)
							staticOwner = static_cast<ClassObject *>(obj.ref.get());
						else if (obj.type == ValueType::INSTANCE && !static_cast<InstanceObject *>(obj.ref.get())->fields.count(name))
							staticOwner = static_cast<InstanceObject *>(obj.ref.get())->klass;
						if (staticOwner) {
							checkFieldAccess(staticOwner, name, line, col);
							auto &mro = staticOwner->mro;
							auto has = std::find_if(mro.begin(), mro.end(), [&](ClassObject *c) { return c->staticFields.count(name) > 0; });
							if (has == mro.end())
								throw AttributeError((obj.type == ValueType::CLASS ? "Class '" + staticOwner->name + "' has no attribute '" : "Instance has no property '") + name + "'", line, col);
							if (obj.type == ValueType::INSTANCE)
								staticOwner = *has; // through the class itself a write makes the subclass's own field, as `C.x = v` does
							oldVal = (*has)->staticFields[name];
							if (oldVal.isConst)
								throw ConstError("Cannot assign to const field '" + staticOwner->name + "." + name + "'", line, col);
						} else if (obj.type == ValueType::INSTANCE) {
							auto *instance = static_cast<InstanceObject *>(obj.ref.get());
							checkFieldAccess(instance->klass, name, line, col);
							if (instance->fields.find(name) != instance->fields.end()) {
								oldVal = instance->fields[name];
								if (fieldFlagsOf(instance->klass, name) & 1)
									throw ConstError("Cannot assign to const field '" + name + "'", line, col);
							} else {
								for (auto *anc : instance->klass->mro)
									if (!staticOwner && anc->staticFields.count(name))
										staticOwner = anc;
								if (!staticOwner)
									throw AttributeError("Instance has no property '" + name + "'", line, col);
							}
						}
						if (staticOwner) {
							oldVal = staticOwner->staticFields[name];
							if (staticOwner->mro.size() > 1 && classIsA(staticOwner, "Enum"))
								throw ConstError("Cannot change member '" + name + "' of enum '" + staticOwner->name + "'", line, col).help("declare every member inside the enum body");
							if (oldVal.isConst)
								throw ConstError("Cannot assign to const field '" + staticOwner->name + "." + name + "'", line, col);
						} else if (obj.type == ValueType::INSTANCE) { // read above
						} else if (obj.type == ValueType::DICT) {
							auto *dictObj = static_cast<DictObject *>(obj.ref.get());
							Value key = Value::String(name);
							if (dictObj->items.find(key) != dictObj->items.end()) {
								oldVal = dictObj->items[key];
							} else {
								throw AttributeError("Dictionary has no property '" + name + "'", line, col);
							}
						} else {
							throw AttributeError("Cannot increment property on this object type", line, col);
						}

						Value newVal;
						if (oldVal.type == ValueType::INT) {
							{ long long r; newVal = __builtin_add_overflow(oldVal.iVal, isInc ? 1LL : -1LL, &r) ? BigIntObject::add(Value::BigInt(oldVal.iVal), Value::BigInt(isInc ? 1 : -1)) : Value::Int(r); }
						} else if (oldVal.type == ValueType::BIGINT) {
							newVal = BigIntObject::add(oldVal, Value::BigInt(isInc ? 1 : -1));
						} else if (oldVal.type == ValueType::FLOAT) {
							newVal = Value::Float(oldVal.fVal + (isInc ? 1.0 : -1.0));
						} else if (oldVal.type == ValueType::INSTANCE || oldVal.type == ValueType::FIXED) { // an object: its __increment__ / __decrement__ (or the += / + fallbacks)
							Value cur = oldVal;
							if (!isPrefix && cur.type == ValueType::INSTANCE)
								oldVal = deepCopy(cur); // the postfix result is the value before an in-place dunder
							incDecValue(cur, isInc, line, col);
							newVal = pop();
						} else {
							throw TypeError("Increment/Decrement requires numeric property", line, col);
						}

						if (staticOwner) {
							checkFieldWrite(staticOwner, name, &oldVal, newVal, staticOwner->name + "." + name, line, col);
							if (auto sp = fieldSpecOf(staticOwner, name))
								enforceType(newVal, sp, "field '" + staticOwner->name + "." + name + "'", line, col);
							newVal.isLocked = oldVal.isLocked;
							if (!staticOwner->staticFields.count(name))
								g_classEpoch++;
							storeField(staticOwner->staticFields[name], Value(newVal));
						} else if (obj.type == ValueType::INSTANCE) {
							auto *instance = static_cast<InstanceObject *>(obj.ref.get());
							checkFieldWrite(instance->klass, name, &oldVal, newVal, name, line, col); // `a.x++` past INT_MAX must not grow a locked int
							if (newVal.type != oldVal.type || newVal.type == ValueType::FIXED)
								if (auto sp = fieldSpecOf(instance->klass, name))
									enforceType(newVal, sp, "field '" + name + "'", line, col);
							newVal.isLocked = oldVal.isLocked; // `a.x := 1` stays locked
							instance->fields[name] = newVal;
						} else if (obj.type == ValueType::DICT) {
							auto *dictObj = static_cast<DictObject *>(obj.ref.get());
							Value key = Value::String(name);
							dictObj->items[key] = newVal;
						}

						stack.push_back(isPrefix ? newVal : oldVal);
					}
					DISPATCH();
				}
				OP(OP_CLASS_FIELD) : {
					{
						uint8_t accessByte = *ip++;
						AccessLevel access = (AccessLevel)(accessByte & 3);
						size_t nameIdx = wideName(ip);
						string name = currentChunk->constants[nameIdx].asString();
						Value val = ownString(pop());
						val.isConst = accessByte & 4;
						val.isLocked = accessByte & 8;
						Value classVal = stack.back();
						if (classVal.type != ValueType::CLASS)
							throw RuntimeError(
								"Cannot define static field on non-class", line, col);
						auto *cls = static_cast<ClassObject *>(classVal.ref.get());
						if (cls->staticFields.count(name))
							throw NameError("'" + name + "' is declared twice in class '" + cls->name + "'", line, col).help("remove one declaration, or give them different names");
						g_classEpoch++;
						cls->fieldAccess[name] = access;
						if (accessByte & 12)
							cls->fieldFlags[name] = (accessByte & 4 ? 1 : 0) | (accessByte & 8 ? 2 : 0);
						if (auto sp = declSpec(name))
							cls->fieldSpecs[name] = sp;
						if (cls->mro.size() > 1 && classIsA(cls, "Enum")) {
							// enum members are constants; `let RED` without a value is the previous int member + 1 (first: 0)
							if (val.type == ValueType::NOTYPE) {
								long long next = 0; // after the last int member, own first, then a parent enum's
								bool found = false;
								for (auto *c : cls->mro) {
									for (auto it = c->staticOrder.rbegin(); it != c->staticOrder.rend() && !found; ++it) {
										const Value &prev = c->staticFields[*it];
										if (prev.type == ValueType::INT) {
											next = wrapAdd(prev.iVal, 1);
											found = true;
										}
									}
									if (found)
										break;
								}
								val = Value::Int(next);
							}
							val.isConst = true;
						}
						if (val.type != ValueType::NOTYPE) {
							if (!cls->staticFields.count(name))
								cls->staticOrder.push_back(name);
							cls->staticFields[name] = val;
						}
					}
					DISPATCH();
				}
				OP(OP_DUP) : {
					{
						push(stack.back());
					}
					DISPATCH();
				}
				OP(OP_DUP_2) : {
					{
						if (stack.size() < 2)
							throw UnderflowError("Stack underflow for DUP_2", line,
								col);
						Value top = stack.back();
						Value under = stack[stack.size() - 2];
						stack.push_back(under);
						stack.push_back(top);
					}
					DISPATCH();
				}
				OP(OP_CALL) : {
					YLANG_BACKEDGE_TICK(true); // a call counts too: a recursion without a loop must not starve the other tasks
					if (g_hot.gcAllocCount > 50000 && !g_vmGcOff && taskCtx().activeVMs.size() == 1 && (!g_concGcSafe || g_concGcSafe()) && !isCTLE) {
						gc_collect();
					}
					{
						if ((long)frames.size() >= g_maxCallDepth && takesFrame(stack.back())) // call depth, not slot count; the check below only guards the fixed value stack
							throw RecursionError(recursionText(), line, col);
						if (stack.size() > stackLimit)
							throw RecursionError(
								"Value stack exhausted: too many live values (deep recursion with many locals).",
								line, col);
						uint8_t argCount = *ip++;
						Value callee = pop();
						bool calledInline = false;
						// The stack no longer holds the function. A function that nothing else holds (`make()()`), a closure or a lambda (it can live in a list or dict that its own
						// body clears) is parked in the frame (singleCacheKey: only a cached function uses it) so that it is not freed while it runs.
						auto *cfn = callee.type == ValueType::FUNCTION ? static_cast<FunctionObject *>(callee.ref.get()) : nullptr;
						const bool pin = cfn && !cfn->isCached && (callee.ref.use_count() == 1 || !cfn->captured.empty() || cfn->name.empty());
						if (cfn)
							calledInline = inlineCall(cfn, argCount, ip);
						if (calledInline) {
							if (pin)
								frames.back().singleCacheKey = std::move(callee);
						} else if (callee.type == ValueType::NATIVE_FUNCTION) {
							vector<Value> args(stack.end() - argCount, stack.end());
							stack.erase(stack.end() - argCount, stack.end());
							auto native =
								static_cast<NativeFunctionObject *>(callee.ref.get());
							Value result = native->func(args, line, col);
							stack.push_back(result);
						} else if (callee.type == ValueType::CLASS) {
							Value instance = Value::Instance(callee);
							auto *cls = static_cast<ClassObject *>(callee.ref.get());
							if (cls->isErrorClass)
								initErrorFields(static_cast<InstanceObject *>(instance.ref.get()));
							// the nearest __construct__ up the MRO: a subclass without one uses its parent's
							auto *ctor = cls->findCtor();
							ClassObject *ctorOwner = cls->ctorOwner;
							if (ctor && ctor->access != AccessLevel::PUBLIC && !memberAllowed(ctor->access, ctorOwner)) {
								bool priv = ctor->access == AccessLevel::PRIVATE;
								throw AccessError("Cannot create '" + cls->name + "': its constructor is " + (priv ? "private" : "protected"), line, col)
									.help(priv ? "only methods of '" + ctorOwner->name + "' can call it" : "only '" + ctorOwner->name + "' and its subclasses can call it");
							}
							if (!ctorOwner && argCount > 0)
								throw TooManyArgumentsError("'" + cls->name + "' has no __construct__, so it takes no arguments (got " + std::to_string(argCount) + ")", line, col)
									.help(cls->staticFields.empty() ? "give the class a __construct__ to accept arguments" : "'" + cls->name + "' is a module: call its functions as " + cls->name + ".Name(...), not as a constructor");
							if (cls->hasFieldInit || cls->inheritsFieldInit) // body-level `let self.x` of classes that have no constructor of their own
								for (auto it = cls->mro.rbegin(); it != cls->mro.rend(); ++it) {
									auto fi = (*it)->methods.find("__fields__");
									if (fi != (*it)->methods.end())
										callMethodNested(globals, methodResolver, importResolver, instance, *it, fi->second.func, {}, line, col);
								}
							if (ctorOwner) {
								// `ctor` is looked up again: the field initialisers above ran user code
								Value initMethod = cls->findCtor()->func;
								Value lead[2];
								lead[0] = std::move(instance);
								lead[1].type = ValueType::CLASS;
								lead[1].ref = callee.ref; // obj is the class being built, even for an inherited constructor
								// [args...] becomes [self, obj, args...] in place: moved, a held copy would make a fresh argument look shared
								stack.insert(stack.end() - argCount, std::make_move_iterator(lead), std::make_move_iterator(lead + 2));
								auto *initFn = initMethod.type == ValueType::FUNCTION ? static_cast<FunctionObject *>(initMethod.ref.get()) : nullptr;
								if (!initFn || !inlineCall(initFn, argCount + 2, ip))
									callSynced(initMethod, argCount + 2, line, col);
							} else {
								for (int i = 0; i < argCount; i++)
									pop();
								stack.push_back(instance);
							}
						} else if (callee.type == ValueType::INSTANCE) {
							auto *inst = static_cast<InstanceObject *>(callee.ref.get());
							ClassObject *cls = inst->klass;
							ClassObject::MethodInfo *callMethod = nullptr;
							for (auto *ancestor : cls->mro) {
								if (ancestor->methods.count("__call__")) {
									callMethod = &ancestor->methods["__call__"];
									break;
								}
							}
							if (callMethod) {
								Value classObjVal;
								classObjVal.type = ValueType::CLASS;
								classObjVal.ref = std::shared_ptr<HeapObject>(cls, [](HeapObject *) {});
								vector<Value> args;
								args.reserve(argCount);
								for (int i = 0; i < argCount; i++)
									args.push_back(pop());
								std::reverse(args.begin(), args.end());
								stack.push_back(callee);
								stack.push_back(classObjVal);
								for (auto &a : args)
									stack.push_back(std::move(a)); // moved: a held copy would make a fresh argument look shared
								callSynced(callMethod->func, argCount + 2, line, col);
							} else {
								throw NotCallableError("Instance object is not callable", line, col);
							}
						} else {
							const size_t framesBefore = frames.size();
							callSynced(callee, argCount, line, col);
							if (pin && frames.size() > framesBefore)
								frames.back().singleCacheKey = std::move(callee);
						}
					}
					DISPATCH();
				}
				OP(OP_IMPORT) : {
					{
						if (isCTLE) // loading a module runs its code: never while the compiler is only trying to fold a constant
							throw EnvironmentError("import during compile-time evaluation", line, col);
						uint8_t count = *ip++;
						const bool localImport = (count & 0x80) != 0; // inside a scope: the names become locals, the globals stay untouched
						count &= 0x7f;
						// a local import loads a library into a scratch scope and hands its names to the compiler's local slots
						std::shared_ptr<Env> importTarget = localImport ? std::make_shared<Env>() : globals;
						std::shared_ptr<ModuleInfo> importedMod;
						std::vector<std::string> symbols;
						symbols.reserve(count);
						for (int i = 0; i < count; i++)
							symbols.push_back(pop().asString());
						std::reverse(symbols.begin(), symbols.end());
						std::string libName = pop().asString();
						Value moduleResult;
						bool isStar = (count == 1 && symbols[0] == "*");
						bool isFile = libName.length() > 4 && libName.substr(libName.length() - 4) == ".ymm";
						if (libName.length() > 4 && libName.substr(libName.length() - 4) == ".ymm") {
							namespace fs = std::filesystem;
							fs::path p(libName);
							std::error_code ec;
							// D172: relative to the folder of the file that imports it first (the main program counts), then the working directory
							if (p.is_relative() && !moduleDir.empty() && fs::is_regular_file(fs::path(moduleDir) / p, ec))
								p = fs::path(moduleDir) / p;
							if (!fs::is_regular_file(p, ec)) {
								std::string inst = installedYmmPath(libName); // an installed library (yenv install)
								if (!inst.empty()) p = inst;
							}
							if (!fs::is_regular_file(p, ec))
								throw ModuleNotFoundError("Module file not found: " + libName, line, col)
									.help(moduleDir.empty() ? string("the path is relative to the directory the program is run from") : "looked in the folder of the importing file (" + moduleDir + ") and in the directory the program is run from");
							std::string absPath = fs::weakly_canonical(fs::absolute(p, ec), ec).string();
							std::shared_ptr<ModuleInfo> mod;
							for (auto &m : loadedModules)
								if (m->absPath == absPath)
									mod = m;
							if (!mod) {
								if (importStack.count(absPath))
									throw CircularImportError("Circular import detected: " + libName, line, col)
										.help("a module cannot import (directly or through others) a module that is still being loaded");
								std::ifstream file(absPath, std::ios::binary);
								if (!file)
									throw FileNotFoundError("Unable to read module: " + libName, line, col);
								std::stringstream buffer;
								buffer << file.rdbuf();
								auto info = std::make_shared<ModuleInfo>();
								info->env = std::make_shared<Env>();
								info->env->parent = builtinEnv;
								info->env->vars.order = std::make_shared<std::vector<string>>();
								info->file = p.string();
								info->absPath = absPath;
								info->source = buffer.str();
								registerModuleSource(info->file, info->source);
								importStack.insert(absPath);
								Chunk *moduleChunk = new Chunk; // functions point into it for the rest of the run
								try {
									auto prevModule = currentLoadingModule;
									currentLoadingModule = info; // functions compiled now remember this module
									try {
										lexErrors.clear();
										PragmaInfo pragma = scanPragma(info->source); // each file has its own mode
										LexPathScope lexPath(info->file); // <<import>> in a module is relative to the module
										auto tokens = tokenize(pragma.cleaned);
										Parser parser(tokens);
										parser.checkFallOff = !pragma.strict;
										parser.strictFile = pragma.strict;
										parser.moduleFile = pragma.module;
										ByteCodeCompiler moduleCompiler(moduleChunk);
										// the same strict parse as the main file: any lexer or syntax error stops the import
										vector<Stmt *> moduleStmts;
										while (!parser.isAtEnd())
											if (Stmt *stmt = parser.parseStmtRecovering())
												moduleStmts.push_back(stmt);
										if (!pragma.errors.empty())
											throw pragma.errors.front();
										if (!lexErrors.empty()) {
											LangError first = lexErrors.front();
											lexErrors.clear();
											throw first;
										}
										if (!parser.errors.empty())
											throw parser.errors.front();
										{
											auto md = moduleDiagnostics(pragma, moduleStmts, info->file); // `#module`: no main(), the name is the file's
											if (!md.empty())
												throw strictToError(md);
										}
										info->privateNames = parser.privateNames;
										if (pragma.strict) { // the same checker as for the main file; a strict module that fails it is not loaded
											StrictOptions sopts;
											sopts.file = info->file;
											for (auto &kv : builtinEnv->vars)
												sopts.knownBuiltins.push_back(kv.first);
											auto strictErrors = strictCheckAll(moduleStmts, sopts);
											if (!strictErrors.empty())
												throw strictToError(strictErrors);
										}
										for (Stmt *stmt : moduleStmts)
											moduleCompiler.compileStmt(stmt);
										moduleCompiler.emitByte(OpCode::OP_NONE, 0, 0);
										moduleCompiler.emitByte(OpCode::OP_RETURN, 0, 0);
									} catch (...) {
										currentLoadingModule = prevModule;
										throw;
									}
									currentLoadingModule = prevModule;
									anyModuleLoaded = true;
									if (!homeGlobals)
										homeGlobals = globals;
									VM moduleVM;
									moduleVM.globals = info->env;
									moduleVM.moduleDir = p.parent_path().string();
									moduleVM.methodResolver = this->methodResolver;
									moduleVM.importResolver = this->importResolver;
									moduleVM.importStack = importStack; // so a cycle is seen through the nested VM
									moduleVM.run(*moduleChunk);
								} catch (LangError &e) {
									importStack.erase(absPath);
									// whatever was recorded so far (no file yet) happened inside this module
									if (e.file.empty())
										e.file = info->file;
									for (auto &t : e.trace)
										if (t.file.empty())
											t.file = info->file;
									throw;
								} catch (...) {
									importStack.erase(absPath);
									throw;
								}
								importStack.erase(absPath);
								loadedModules.push_back(info);
								mod = info;
							}
							importedMod = mod;
							if (mod->exportVal.type != ValueType::DICT) {
								auto exportDict = std::make_shared<DictObject>();
								for (const auto &key : mod->env->vars.orderedNames())
									if (!mod->privateNames.count(key))
										exportDict->items[Value::String(key)] = mod->env->vars.at(key).value;
								mod->exportVal = Value::Dict(exportDict->items);
								auto *md = static_cast<DictObject *>(mod->exportVal.ref.get());
								md->isModule = true;
								md->moduleEnv = mod->env;
								mod->exportVal.isConst = true;
							}
							moduleResult = mod->exportVal;
							for (const auto &[key, var] : mod->env->vars) {
								if (localImport)
									break;
								if (mod->privateNames.count(key))
									continue; // `import * from` skips what the module keeps to itself
								if (isStar && !globals->exists(key))
									globals->set(key, var.value, var.isLocked, var.isConst);
								else if (!isStar && var.isConst && !globals->exists(key) && std::find(symbols.begin(), symbols.end(), key) != symbols.end())
									globals->set(key, var.value, var.isLocked, true); // a named const import stays const
							}
						} else {
							if (this->importResolver) {
								try {
									if (!isStar && !localImport) // a name that is already bound would hide that the module has no such symbol: load into a scratch scope to check
										for (const auto &sym : symbols)
											if (globals->exists(sym)) {
												auto scratch = std::make_shared<Env>();
												this->importResolver(libName, symbols, scratch);
												if (!scratch->existsLocal(sym))
													throw InvalidImportError("Module '" + libName + "' does not export '" + sym + "'", line, col);
											}
									if (symbols.empty() || localImport)
										this->importResolver(libName, symbols, importTarget);
									else
										importNames(this->importResolver, libName, symbols, globals);
								} catch (LangError &e) {
									if (e.line == 0) { // the resolver does not know where the import is
										e.line = line;
										e.col = col;
									}
									throw;
								}
								if (count == 0) {
									if (importTarget->exists(libName))
										moduleResult = importTarget->get(libName);
									else
										moduleResult = Value::None();
								} else
									moduleResult = Value::None();
							} else
								throw EnvironmentError("Import resolver not linked!", line, col);
						}
						if (count == 0)
							stack.push_back(moduleResult);
						else {
							if (isStar) {
								stack.push_back(Value::None());
							} else {
								auto findVal = [&](std::string key) -> Value {
									if (importedMod && importedMod->privateNames.count(key))
										throw ModuleError("'" + key + "' is private in the module '" + libName + "'", line, col)
											.help("a name under `#private:` is for the module's own code; import a public name, or move '" + key + "' above `#private:` in the module");
									if (moduleResult.type == ValueType::DICT) {
										auto *d = static_cast<DictObject *>(moduleResult.ref.get());
										Value k = Value::String(key);
										if (d->items.count(k)) {
											d->refreshModule(k);
											return d->items.at(k);
										}
									}
									if (!isFile && importTarget->exists(key)) // built-in modules define their symbols in the scope they load into
										return importTarget->get(key);
									auto err = InvalidImportError("Module '" + libName + "' does not export '" + key + "'", line, col);
									if (moduleResult.type == ValueType::DICT) {
										std::vector<std::string> names;
										for (auto &kv : static_cast<DictObject *>(moduleResult.ref.get())->items)
											names.push_back(kv.first.asString());
										string nearest = closestMatch(key, names);
										if (libName == "FileStream" && !removedFileName(key).empty())
											err.help("'" + key + "' was renamed '" + removedFileName(key) + "'");
										else if (!nearest.empty())
											err.help("did you mean '" + nearest + "'?");
									}
									throw err;
								};
								for (const auto &sym : symbols) {
									Value v = findVal(sym);
									if (localImport) { // locals carry their const flag on the value
										auto &srcVars = importedMod ? importedMod->env->vars : importTarget->vars;
										auto sv = srcVars.find(sym);
										if ((sv != srcVars.end() && sv->second.isConst) || v.type == ValueType::FUNCTION || v.type == ValueType::NATIVE_FUNCTION || v.type == ValueType::OVERLOAD || v.type == ValueType::CLASS)
											v.isConst = true;
									}
									stack.push_back(v);
								}
							}
						}
						if (localImport && count == 0)
							stack.back().isConst = true; // the module name is a constant
					}
					DISPATCH();
				}
				OP(OP_WIDE) : { // hi, then the instruction whose name operand (the constant index of a name) has this high byte
					wideHi = (unsigned)ip[0] << 8;
					instruction = static_cast<OpCode>(ip[1]);
					ip += 2;
#ifdef USE_COMPUTED_GOTOS
					goto *dispatch_table[static_cast<size_t>(instruction)];
#else
					goto wide_redispatch;
#endif
				}
				OP(OP_DEBUG_NAME) : {
					{
						size_t nameIndex = wideName(ip);
						[[maybe_unused]] const string &name = currentChunk->constants[nameIndex].asString();

#ifdef VM_DEBUG_MODE
						stack.back().__DEBUGGING__NAME__ = name;
#endif
					}
					DISPATCH();
				}
				OP(OP_SET_FLAGS) : {
					{
						uint8_t flags = *ip++;
						if (stack.empty())
							throw UnderflowError("Stack underflow", line, col);
						Value &top = stack.back();
						if (flags & 0x08) { // `return self.name`: the caller gets a copy of a string field, never the field's own string
							if (top.type == ValueType::STRING && top.ref.use_count() > 1) {
								const bool c = top.isConst, l = top.isLocked;
								top = Value::String(static_cast<StringObject *>(top.ref.get())->value);
								top.isConst = c;
								top.isLocked = l;
							}
							DISPATCH();
						}
						if (flags & 0x04) { // `let acc = constParam` of an object: the variable is not const, the object stays so
							if (top.type == ValueType::INSTANCE && top.isConst && !(flags & 0x01)) {
								top.isConst = false;
								top.frozen = true;
							}
							if (!(flags & 0x03)) DISPATCH();
						}
						top.isConst = (flags & 0x01);
						if (top.type == ValueType::REFERENCE)
							top.frozen = false; // `let const r = @x`: const by itself
						top.isLocked = (flags & 0x02);
					}
					DISPATCH();
				}
				OP(OP_LIST_APPEND) : {
					{
						uint8_t slot = *ip++;
						Value val = pop();
						Value &listVal = stack[stack.size() - slot]; // slot: how far below the top the container sits
						if (listVal.type != ValueType::LIST)
							throw TypeError("Append target is not a list", line, col);
						auto *list = static_cast<ListObject *>(listVal.ref.get());
						ownStored(val);
						list->elements.push_back(val);
					}
					DISPATCH();
				}
				OP(OP_SET_ADD) : {
					{
						uint8_t slot = *ip++;
						Value val = pop();
						Value &setVal = stack[stack.size() - slot]; // slot: how far below the top the container sits
						if (setVal.type != ValueType::SET)
							throw TypeError("Add target is not a set", line, col);
						auto *set = static_cast<SetObject *>(setVal.ref.get());
						setAdd(set->elements, val);
					}
					DISPATCH();
				}
				OP(OP_DICT_SET) : {
					{
						uint8_t slot = *ip++;
						Value val = pop();
						Value key = pop();
						Value &dictVal = stack[stack.size() - slot]; // slot: how far below the top the container sits
						if (dictVal.type != ValueType::DICT)
							throw TypeError("Target is not a dict", line, col);
						auto *dict = static_cast<DictObject *>(dictVal.ref.get());
						if (key.type == ValueType::LIST || key.type == ValueType::BYTES ||
							 key.type == ValueType::SET ||
							 key.type == ValueType::DICT) {
							if (key.type == ValueType::DICT)
								throw TypeError("Dictionary cannot be used as a key",
									line, col);
							key = deepCopy(key);
							key.isConst = true;
						}
						ownStored(val);
						dictSlot(dict->items, key) = val;
					}
					DISPATCH();
				}
				OP(OP_LIST_TO_TUPLE) : {
					{
						Value v = pop();
						if (v.type != ValueType::LIST)
							throw TypeError("Expected list for tuple conversion", line,
								col);
						auto *list = static_cast<ListObject *>(v.ref.get());
						stack.push_back(Value::Tuple(list->elements));
					}
					DISPATCH();
				}
				OP(OP_LIST_TO_VECTOR) : {
					{
						Value v = pop();
						if (v.type != ValueType::LIST)
							throw TypeError("Expected list for vector conversion",
								line, col);
						auto *list = static_cast<ListObject *>(v.ref.get());
						for (const auto &el : list->elements)
							if (!el.isNumber())
								throw TypeError("Vector elements must be numbers", line,
									col);
						stack.push_back(Value::Vector(list->elements));
					}
					DISPATCH();
				}
				OP(OP_BUILD_FSTRING) : {
					{
						uint8_t count = *ip++;
						int startPos = (int)stack.size() - count;
						std::string finalStr;
						for (int i = 0; i < count; i++) {
							Value v = stack[startPos + i];
							finalStr += v.type == ValueType::STRING ? v.asString()
																				 : valueToString(v);
						}
						for (int i = 0; i < count; i++)
							stack.pop_back();
						stack.push_back(Value::String(finalStr));
					}
					DISPATCH();
				}
				OP(OP_GET_LOCAL) : {
					{
						uint8_t slot = *ip++;
						const Value &val = stack[frame->basePointer + slot];
						if (isCTLE && val.type == ValueType::NOTYPE) {
							throw CTLEAbort();
						}
						if (val.type == ValueType::REFERENCE) {
							push(*(val.get_ptr_safe()));
							if (val.isConst)
								stack.back().isConst = true;
						} else
							push(val);
					}
					DISPATCH();
				}
				OP(OP_SET_LOCAL) : {
					{
						uint8_t slot = *ip++;
						Value &slotVal = stack[frame->basePointer + slot];
						const Value &nv = stack.back();
						if (!slotVal.isConst && slotVal.type == nv.type && (nv.type == ValueType::INT || nv.type == ValueType::FLOAT || nv.type == ValueType::BOOL) && !nv.ref && !slotVal.ref) {
							slotVal.iVal = nv.iVal; // same 8 bytes for int/float/bool; flags stay the slot's
							slotVal.isAddress = nv.isAddress;
						} else
							storeLocal(slotVal);
					}
					DISPATCH();
				}
				OP(OP_SET_LOCAL_POP) : {
					{
						uint8_t slot = *ip++;
						Value &slotVal = stack[frame->basePointer + slot];
						const Value &nv = stack.back();
						if (!slotVal.isConst && slotVal.type == nv.type && (nv.type == ValueType::INT || nv.type == ValueType::FLOAT || nv.type == ValueType::BOOL) && !nv.ref && !slotVal.ref) {
							slotVal.iVal = nv.iVal;
							slotVal.isAddress = nv.isAddress;
						} else
							storeLocal(slotVal);
						stackLife->kill(stack.size() - 1);
						stack.pop_back();
					}
					DISPATCH();
				}
				OP(OP_REF_LOCAL) : {
					{
						uint8_t slot = *ip++;
						size_t idx = frame->basePointer + slot;
						Value *ptr = &stack[idx];
						if (!invokeRefHook(ptr, line, col)) {
							if (ptr->type == ValueType::REFERENCE) {
								stack.push_back(*ptr); // already a reference: pass it on
								constPlace(stack.back(), ptr->isConst);
							} else {
								StackLife &life = *stackLife;
								if (idx >= life.gen.size())
									life.gen.resize(idx + 1, 0);
								if (!life.gen[idx])
									life.gen[idx] = ++life.next;
								life.any = true;
								Value r = Value::FromExisting(std::make_shared<StackRefObject>(stackLife, idx, life.gen[idx]), ValueType::REFERENCE);
								constPlace(r, ptr->isConst);
								stack.push_back(r);
							}
						}
					}
					DISPATCH();
				}
				OP(OP_REF_VAR) : {
					{
						size_t nameIndex = wideName(ip);
						string name = currentChunk->constants[nameIndex].asString();
						if (!globals->exists(name))
							throw undefinedName(name, globals.get(), line, col);
						Var &v = globals->lookup(name);
						Value *ptr = v.alias ? v.alias : &v.value;
						if (!invokeRefHook(ptr, line, col)) {
							stack.push_back(Value::FromExisting(std::make_shared<VarRefObject>(globals, name), ValueType::REFERENCE));
							constPlace(stack.back(), v.isConst || ptr->isConst); // like a reference to a local
						}
					}
					DISPATCH();
				}
				OP(OP_REF_INDEX_ARG) : {
					bool asValue;
					{
						const ValueType b = stack[stack.size() - 2].type, k = stack.back().type;
						asValue = b == ValueType::STRING || b == ValueType::TUPLE || b == ValueType::BYTES || ((b == ValueType::LIST || b == ValueType::VECTOR) && k != ValueType::INT && k != ValueType::BIGINT);
					}
					if (asValue && stack[stack.size() - 2].type == ValueType::TUPLE && stack.back().type == ValueType::INT) {
						const auto &el = static_cast<TupleObject *>(stack[stack.size() - 2].ref.get())->elements;
						const long long k = stack.back().iVal < 0 ? stack.back().iVal + (long long)el.size() : stack.back().iVal;
						if (k >= 0 && k < (long long)el.size()) {
							{
								Value e = el[k];
								stack.pop_back();
								stack.back() = std::move(e);
							}
							shallowCopyTop(false); // the function may change its parameter, but not what the tuple holds
							DISPATCH();
						}
					}
					if (asValue) goto index_value;
					goto index_ref;
				}
				OP(OP_REF_INDEX) : index_ref : {
					{
						Value index = pop();
						Value base = pop();
						std::shared_ptr<HeapObject> owner = base.ref;
						if (base.type == ValueType::LIST) {
							auto *list = static_cast<ListObject *>(base.ref.get());
							if (index.type == ValueType::BIGINT) throw IndexError("List index out of range", line, col);
							if (index.type != ValueType::INT) throw TypeError("List index must be an integer", line, col);
							long long idx = index.asInt();
							if (idx < 0)
								idx += (long long)list->elements.size();
							if (idx < 0 || idx >= (long long)list->elements.size())
								throw IndexError("List index out of range", line, col);
							if (list->elements[idx].type == ValueType::INSTANCE && invokeRefHook(&list->elements[idx], line, col)) {
								// `@xs[i]` of an object with __ref__: the hook's result is bound (ruling 3, 2026-12-14)
							} else {
								stack.push_back(Value::FromExisting(std::make_shared<ListRefObject>(std::static_pointer_cast<ListObject>(base.ref), idx), ValueType::REFERENCE));
								constPlace(stack.back(), base.isConst);
							}
						} else if (base.type == ValueType::VECTOR) {
							auto *vec = static_cast<VectorObject *>(base.ref.get());
							long long idx = index.asInt();
							if (idx < 0)
								idx += (long long)vec->elements.size();
							if (idx < 0 || idx >= (long long)vec->elements.size())
								throw IndexError("Vector index out of range", line, col);
							stack.push_back(Value::FromExisting(std::make_shared<VectorRefObject>(owner, (int)idx), ValueType::REFERENCE));
							constPlace(stack.back(), base.isConst);
						} else if (base.type == ValueType::DICT) {
							auto dictObj = std::static_pointer_cast<DictObject>(base.ref);
							if (dictObj->items.find(index) == dictObj->items.end())
								throw KeyError("Cannot take a reference to a missing dictionary key", line, col);
							if (dictObj->items.find(index)->second.type == ValueType::INSTANCE && invokeRefHook(&dictObj->items.find(index)->second, line, col)) {
								// `@d[k]` of an object with __ref__: the hook's result is bound (ruling 3)
							} else {
								stack.push_back(Value::FromExisting(std::make_shared<DictRefObject>(dictObj, index), ValueType::REFERENCE));
								constPlace(stack.back(), base.isConst);
							}
						} else {
							throw OwnershipError("Cannot take reference of this type (" + typeSpecName(base.type) + " elements cannot be referenced)", line, col);
						}
					}
					DISPATCH();
				}
				OP(OP_INC_LOCAL) : {
					{
						uint8_t *slotp = ip;
						uint8_t slot = *slotp; // ip moves once, at the end: a read-modify-write of the spilled ip is a store-forwarding stall on the hot path
						int idx = frame->basePointer + slot;
						if (isCTLE && stack[idx].type == ValueType::NOTYPE) {
							throw CTLEAbort();
						}
						Value *target = &stack[idx];
						if (target->type == ValueType::REFERENCE) {
							if (target->isConst)
								throw ConstError("Cannot assign to const reference", line, col);
							target = target->get_ptr_safe();
						}
						if (target->isConst)
							throw ConstError("Cannot assign to const variable", line, col);
						// the SET_LOCAL_POP the compiler put after this instruction only stores results of the general path
						if (target->type == ValueType::INT && target->iVal != LLONG_MAX) {
							target->iVal++;
							ip = slotp + 3;
						} else if (target->type == ValueType::FLOAT) {
							target->fVal++;
							ip = slotp + 3;
						} else if (ip++, target->type == ValueType::INSTANCE) { // x++ / x += 1 on an object: __increment__, else __plus_eq__, else __plus__
							Value self = *target;
							Value one = Value::Int(1);
		one.fw = 0x40; // FW_LITERAL: `x++` counts as a literal 1
							if (!invokeInplaceDunder(self, one, "__increment__", line, col, true) && !invokeInplaceDunder(self, one, "__plus_eq__", line, col) &&
								 !invokeInplaceDunder(self, one, "__plus__", line, col))
								throw TypeError("Unsupported operand type for ++ (or += 1): " + static_cast<InstanceObject *>(self.ref.get())->klass->name, line, col)
									.help("define __increment__ (or __plus_eq__/__plus__) in the class");
							Value r = pop();
							target = &stack[idx]; // the dunder may have grown the stack
							if (target->type == ValueType::REFERENCE)
								target = target->get_ptr_safe();
							if (target->isLocked && r.type != target->type)
								throw TypeError("Cannot change type of locked variable", line, col);
							r.isConst = target->isConst; // flags first: the store may run a __destruct__ that frees the slot (an element of a list it empties)
							r.isLocked = target->isLocked;
							*target = r;
							ip += 2;
						} else { // same as `x += 1`: BigInt on overflow, string concatenation, errors for the rest
							Value r;
							try {
								{ Value one1 = Value::Int(1); one1.fw = 0x40; r = EvaluateConstBinaryAt(line, col, TokenType::PLUS, *target, one1); }
							} catch (const std::runtime_error &e) {
								throwOpError(e, line, col);
							}
							if ((target->isLocked || stack[idx].isLocked) && lockForbids(stack[idx], *target, r)) // a typed `@x: int` parameter pins the target too
								throw TypeError(r.type == ValueType::BIGINT ? string("Cannot change type of locked variable (an int() stays an int(); no growing into a BigInt)") : "Cannot change type of locked variable: it holds " + typeSpecName(target->type) + ", got " + typeSpecName(r.type), line, col);
							if (r.type != target->type && stack[idx].type == ValueType::REFERENCE && stack[idx].ref) // `for @v in typed_list`, `let r = @xs[0]`: the element type applies
								static_cast<RefObject *>(stack[idx].ref.get())->checkStore(r, line, col);
							r.isConst = target->isConst; // flags first: the store may run a __destruct__ that frees the slot (an element of a list it empties)
							r.isLocked = target->isLocked;
							*target = r;
							ip += 2;
						}
					}
					DISPATCH();
				}
				OP(OP_JUMP_IF_NOT_LT) : {
					{
						uint8_t slot = *ip++;
						uint8_t constIdx = *ip++;
						uint16_t offset = (uint16_t)((ip[0] << 8) | ip[1]);
						ip += 2;
						int idx = frame->basePointer + slot;
						if (isCTLE && stack[idx].type == ValueType::NOTYPE) {
							throw CTLEAbort();
						}
						const Value &cur = stack[idx];
						const Value &limit = currentChunk->constants[constIdx];
						if (cur.type == ValueType::INT) {
							if (cur.iVal >= limit.iVal)
								ip += offset;
						} else { // not an int (yet): the general `<`
							Value v = cur;
							while (v.type == ValueType::REFERENCE && v.get_ptr_safe())
								v = *v.get_ptr_safe();
							if (!lessValue(v, limit, globals, methodResolver, importResolver))
								ip += offset;
						}
					}
					DISPATCH();
				}
				OP(OP_SWITCH_TABLE) : {
					{
						Value val = stack.back();
						uint8_t minIdx = *ip++;
						uint8_t count = *ip++;
						if (val.type == ValueType::INT) {
							long long minVal = currentChunk->constants[minIdx].iVal;
							long long jumpIdx = wrapSub(val.iVal, minVal);
							if (jumpIdx >= 0 && jumpIdx < count) {
								uint8_t *tableEntry = ip + (jumpIdx * 2);
								uint16_t offset = (uint16_t)((tableEntry[0] << 8) | tableEntry[1]);
								ip = tableEntry + 2 + offset;
							} else
								ip += (count * 2);
						} else
							ip += (count * 2);
					}
					DISPATCH();
				}
				OP(OP_CONSTANT) : {
					{
						uint8_t index = *ip++;
						push(freshConstant(currentChunk->constants[index]));
					}
					DISPATCH();
				}
				OP(OP_CONSTANT_LONG) : {
					{
						uint8_t hi = *ip++;
						uint8_t lo = *ip++;
						uint16_t index = (uint16_t)((hi << 8) | lo);
						push(freshConstant(currentChunk->constants[index]));
					}
					DISPATCH();
				}
				OP(OP_TRUE) : {
					{
						stack.push_back(Value::Bool(true));
					}
					DISPATCH();
				}
				OP(OP_FALSE) : {
					{
						stack.push_back(Value::Bool(false));
					}
					DISPATCH();
				}
				OP(OP_NONE) : {
					{
						stack.push_back(Value::None());
					}
					DISPATCH();
				}
				OP(OP_NOTYPE) : {
					{
						stack.push_back(Value::NoType());
					}
					DISPATCH();
				}
				OP(OP_POP_UNDER) : {
					{
						const size_t n = *ip++;
						Value top = std::move(stack.back());
						stack.pop_back();
						stackLife->kill(stack.size());
						for (size_t i = 0; i < n && !stack.empty(); i++) { // newest first, like the pops that end a scope; a destructor may run user code
							stackLife->kill(stack.size() - 1);
							stack.pop_back();
						}
						stack.push_back(std::move(top));
					}
					DISPATCH();
				}
				OP(OP_POP) : {
					{
						if (!stack.empty()) {
							stackLife->kill(stack.size() - 1);
							stack.pop_back();
						}
					}
					DISPATCH();
				}
				OP(OP_POP_CHECK) : {
					{
						stackLife->kill(stack.size() - 1);
						stack.pop_back();
						if (__builtin_expect(g_hot.pendingWarning, 0))
							raisePendingTasks();
					}
					DISPATCH();
				}
				OP(OP_IADD) : {
					bool goToAdd = false;
					if (stack[stack.size() - 2].type != ValueType::STRING && stack[stack.size() - 2].type != ValueType::INSTANCE)
						goto execute_op_add; // only strings (in place) and objects (__plus_eq__) differ from +
					{
						Value b = pop();
						Value a = pop();
						// `s += t`: append in place when only the target and this copy own the string (never the constant of the program: the right side may have replaced the target) (O(1) amortized instead of O(n))
						if (a.type == ValueType::STRING && b.type == ValueType::STRING && !a.isConst && a.ref.use_count() == 2 && a.ref.get() != borrowedStr && !static_cast<StringObject *>(a.ref.get())->literal) {
							static_cast<StringObject *>(a.ref.get())->value += b.asString();
							stack.push_back(a);
						} else if (!invokeInplaceDunder(a, b, "__plus_eq__", line, col)) {
							stack.push_back(a);
							stack.push_back(b);
							goToAdd = true;
						}
					}
					if (goToAdd) {
						goto execute_op_add;
					}
					DISPATCH();
				}
				OP(OP_FAST_IADD) : {
					{
						Value b = pop();
						Value a = pop();
						if (a.type != ValueType::INT || b.type != ValueType::INT)
							throw TypeError("FAST_IADD needs two int operands", line, col);
						long long res;
						if (__builtin_add_overflow(a.iVal, b.iVal, &res)) {
							stack.push_back(BigIntObject::add(Value::BigInt(a.iVal), Value::BigInt(b.iVal)));
						} else {
							stack.push_back(Value::Int(res));
						}
					}
					DISPATCH();
				}
				OP(OP_FAST_ISUB) : {
					{
						Value b = pop();
						Value a = pop();
						if (a.type != ValueType::INT || b.type != ValueType::INT)
							throw TypeError("FAST_ISUB needs two int operands", line, col);
						long long res;
						if (__builtin_sub_overflow(a.iVal, b.iVal, &res)) {
							stack.push_back(BigIntObject::sub(Value::BigInt(a.iVal), Value::BigInt(b.iVal)));
						} else {
							stack.push_back(Value::Int(res));
						}
					}
					DISPATCH();
				}
				OP(OP_FAST_IMUL) : {
					{
						Value b = pop();
						Value a = pop();
						if (a.type != ValueType::INT || b.type != ValueType::INT)
							throw TypeError("FAST_IMUL needs two int operands", line, col);
						long long res;
						if (__builtin_mul_overflow(a.iVal, b.iVal, &res)) {
							stack.push_back(BigIntObject::mul(Value::BigInt(a.iVal), Value::BigInt(b.iVal)));
						} else {
							stack.push_back(Value::Int(res));
						}
					}
					DISPATCH();
				}
				OP(OP_FAST_IDIV) : {
					{
						Value b = pop();
						Value a = pop();
						if (a.type != ValueType::INT || b.type != ValueType::INT)
							throw TypeError("FAST_IDIV needs two int operands", line, col);
						if (b.iVal == 0) {
							throw DivisionByZeroError("Division by zero", line, col);
						}
						if (b.iVal == -1 && a.iVal == LLONG_MIN) { // the one quotient that does not fit: no hardware trap
							stack.push_back(BigIntObject::sub(Value::Int(0), Value::BigInt(a.iVal)));
							DISPATCH_SCOPED();
						}
						long long q = a.iVal / b.iVal, r = wrapSub(a.iVal, wrapMul(q, b.iVal));
						stack.push_back(Value::Int((r != 0 && ((r ^ b.iVal) < 0)) ? q - 1 : q));
					}
					DISPATCH();
				}
				OP(OP_FAST_FADD) : {
					{
						Value b = pop();
						Value a = pop();
						if (a.type != ValueType::FLOAT || b.type != ValueType::FLOAT)
							throw TypeError("FAST_FADD needs two float operands", line, col);
						stack.push_back(Value::Float(a.fVal + b.fVal));
					}
					DISPATCH();
				}
				OP(OP_FAST_FSUB) : {
					{
						Value b = pop();
						Value a = pop();
						if (a.type != ValueType::FLOAT || b.type != ValueType::FLOAT)
							throw TypeError("FAST_FSUB needs two float operands", line, col);
						stack.push_back(Value::Float(a.fVal - b.fVal));
					}
					DISPATCH();
				}
				OP(OP_FAST_FMUL) : {
					{
						Value b = pop();
						Value a = pop();
						if (a.type != ValueType::FLOAT || b.type != ValueType::FLOAT)
							throw TypeError("FAST_FMUL needs two float operands", line, col);
						stack.push_back(Value::Float(a.fVal * b.fVal));
					}
					DISPATCH();
				}
				OP(OP_FAST_FDIV) : {
					{
						Value b = pop();
						Value a = pop();
						if (a.type != ValueType::FLOAT || b.type != ValueType::FLOAT)
							throw TypeError("FAST_FDIV needs two float operands", line, col);
						if (b.fVal == 0.0) {
							throw DivisionByZeroError("Division by zero", line, col);
						}
						stack.push_back(Value::Float(a.fVal / b.fVal));
					}
					DISPATCH();
				}
				OP(OP_FAST_SADD) : {
					{
						Value b = pop();
						Value a = pop();
						if (a.type != ValueType::STRING || b.type != ValueType::STRING)
							throw TypeError("FAST_SADD needs two string operands", line, col);
						stack.push_back(Value::String(a.asString() + b.asString()));
					}
					DISPATCH();
				}
				OP(OP_CTLE_TICK) : {
					{
						ctleTicks++;
						if (ctleTicks > 50000000) {
							throw CTLEAbort();
						}
					}
					DISPATCH();
				}
				OP(OP_ADD) : {
				execute_op_add:
					{
						{ // int/float fast path: compute into the left operand's slot, no copies, no dunder lookup
							Value &fa = stack[stack.size() - 2];
							const Value &fb = stack.back();
							if (fa.type == ValueType::INT && fb.type == ValueType::INT) {
								long long r;
								if (!__builtin_add_overflow(fa.iVal, fb.iVal, &r)) {
									fa.iVal = r;
									fa.isConst = fa.isLocked = fa.isAddress = false, fa.fw = 0;
									stack.pop_back();
									DISPATCH();
								}
							} else if (fa.type == ValueType::FLOAT && fb.type == ValueType::FLOAT) {
								fa.fVal = fa.fVal + fb.fVal;
								fa.isConst = fa.isLocked = false, fa.fw &= 0x8F;
								stack.pop_back();
								DISPATCH();
							} else if (fixedFast('+', fa, fb)) {
								fa.isConst = fa.isLocked = false, fa.fw &= 0x8F;
								stack.pop_back();
								DISPATCH();
							}
						}
						Value b = pop();
						Value a = pop();
						if (!invokeBinaryDunder(a, b, "__plus__", "__r_plus__", line, col)) {
							try {
								stack.push_back(EvaluateConstBinaryAt(line, col, TokenType::PLUS, a, b));
							} catch (const std::runtime_error &e) {
								throwOpError(e, line, col);
							}
						}
					}
					DISPATCH();
				}
				OP(OP_ISUB) : {
					bool goToSub = false;
					{
						Value b = pop();
						Value a = pop();
						if (!invokeInplaceDunder(a, b, "__minus_eq__", line, col)) {
							stack.push_back(a);
							stack.push_back(b);
							goToSub = true;
						}
					}
					if (goToSub) {
						goto execute_op_sub;
					}
					DISPATCH();
				}
				OP(OP_SUB) : {
				execute_op_sub:
					{
						{ // int/float fast path: compute into the left operand's slot, no copies, no dunder lookup
							Value &fa = stack[stack.size() - 2];
							const Value &fb = stack.back();
							if (fa.type == ValueType::INT && fb.type == ValueType::INT) {
								long long r;
								if (!__builtin_sub_overflow(fa.iVal, fb.iVal, &r)) {
									fa.iVal = r;
									fa.isConst = fa.isLocked = fa.isAddress = false, fa.fw = 0;
									stack.pop_back();
									DISPATCH();
								}
							} else if (fa.type == ValueType::FLOAT && fb.type == ValueType::FLOAT) {
								fa.fVal = fa.fVal - fb.fVal;
								fa.isConst = fa.isLocked = false, fa.fw &= 0x8F;
								stack.pop_back();
								DISPATCH();
							} else if (fixedFast('-', fa, fb)) {
								fa.isConst = fa.isLocked = false, fa.fw &= 0x8F;
								stack.pop_back();
								DISPATCH();
							}
						}
						Value b = pop();
						Value a = pop();
						if (!invokeBinaryDunder(a, b, "__minus__", "__r_minus__", line, col)) {
							try {
								stack.push_back(EvaluateConstBinaryAt(line, col, TokenType::MINUS, a, b));
							} catch (const std::runtime_error &e) {
								throwOpError(e, line, col);
							}
						}
					}
					DISPATCH();
				}
				OP(OP_IDIV) : {
					bool goToDiv = false;
					{
						Value b = pop();
						Value a = pop();
						if (!invokeInplaceDunder(a, b, "__divide_eq__", line, col)) {
							stack.push_back(a);
							stack.push_back(b);
							goToDiv = true;
						}
					}
					if (goToDiv) {
						goto execute_op_div;
					}
					DISPATCH();
				}
				OP(OP_DIV) : {
				execute_op_div:
					{
						Value b = pop();
						Value a = pop();
						if (!invokeBinaryDunder(a, b, "__divide__", "__r_divide__", line, col)) {
							try {
								stack.push_back(EvaluateConstBinaryAt(line, col, TokenType::SLASH, a, b));
							} catch (const std::runtime_error &e) {
								throwOpError(e, line, col);
							}
						}
					}
					DISPATCH();
				}
				OP(OP_IMUL) : {
					bool goToMul = false;
					{
						Value b = pop();
						Value a = pop();
						if (!invokeInplaceDunder(a, b, "__times_eq__", line, col)) {
							stack.push_back(a);
							stack.push_back(b);
							goToMul = true;
						}
					}
					if (goToMul) {
						goto execute_op_mul;
					}
					DISPATCH();
				}
				OP(OP_MUL) : {
				execute_op_mul:
					{
						{ // int/float fast path: compute into the left operand's slot, no copies, no dunder lookup
							Value &fa = stack[stack.size() - 2];
							const Value &fb = stack.back();
							if (fa.type == ValueType::INT && fb.type == ValueType::INT) {
								long long r;
								if (!__builtin_mul_overflow(fa.iVal, fb.iVal, &r)) {
									fa.iVal = r;
									fa.isConst = fa.isLocked = fa.isAddress = false, fa.fw = 0;
									stack.pop_back();
									DISPATCH();
								}
							} else if (fa.type == ValueType::FLOAT && fb.type == ValueType::FLOAT) {
								fa.fVal = fa.fVal * fb.fVal;
								fa.isConst = fa.isLocked = false, fa.fw &= 0x8F;
								stack.pop_back();
								DISPATCH();
							}
						}
						Value b = pop();
						Value a = pop();
						if (!invokeBinaryDunder(a, b, "__times__", "__r_times__", line, col)) {
							if (a.type == ValueType::LIST && b.type == ValueType::INT) {
								auto *listObj = static_cast<ListObject *>(a.ref.get());
								long long count = b.asInt();
								vector<Value> res;
								if (count > 0 && !listObj->elements.empty()) {
									if ((unsigned long long)count > 50000000ULL / listObj->elements.size()) // not size * count: that wraps for a huge count
										throw MemoryError("List repetition too large", line, col);
									res.reserve(listObj->elements.size() * count);
									ShareInstancesScope share_; // [obj] * n: every slot holds the same object
									for (int i = 0; i < count; i++) {
										for (const auto &elem : listObj->elements)
											res.push_back(deepCopy(elem));
									}
								}
								stack.push_back(Value::List(res));
							} else if ((a.type == ValueType::BYTES && b.type == ValueType::INT) || (a.type == ValueType::INT && b.type == ValueType::BYTES)) {
								const auto &src = bytesOf(a.type == ValueType::BYTES ? a : b);
								long long count = a.type == ValueType::BYTES ? b.iVal : a.iVal;
								std::vector<uint8_t> res;
								if (count > 0 && !src.empty()) {
									if ((unsigned long long)count > 500000000ULL / src.size()) // not size * count: that wraps for a huge count
										throw MemoryError("bytes repetition too large", line, col);
									res.reserve(src.size() * count);
									for (long long i = 0; i < count; i++)
										res.insert(res.end(), src.begin(), src.end());
								}
								stack.push_back(Value::Bytes(std::move(res)));
							} else {
								try {
									stack.push_back(EvaluateConstBinaryAt(line, col, TokenType::STAR, a, b));
								} catch (const std::runtime_error &e) {
									throwOpError(e, line, col);
								}
							}
						}
					}
					DISPATCH();
				}
				OP(OP_IFLOOR_DIV) : {
					bool goToFloorDiv = false;
					{
						Value b = pop();
						Value a = pop();
						if (!invokeInplaceDunder(a, b, "__int_divide_eq__", line, col)) {
							stack.push_back(a);
							stack.push_back(b);
							goToFloorDiv = true;
						}
					}
					if (goToFloorDiv) {
						goto execute_op_int_div;
					}
					DISPATCH();
				}
				OP(OP_FLOOR_DIV) : {
				execute_op_int_div:
					{
						{ // int // int (divisor not 0 / -1): same result as EvaluateConstBinary
							Value &fa = stack[stack.size() - 2];
							const Value &fb = stack.back();
							if (fa.type == ValueType::INT && fb.type == ValueType::INT && fb.iVal != 0 && fb.iVal != -1) {
								long long q = fa.iVal / fb.iVal, r = fa.iVal - q * fb.iVal;
								fa.iVal = (r != 0 && ((r ^ fb.iVal) < 0)) ? q - 1 : q;
								fa.isConst = fa.isLocked = fa.isAddress = false, fa.fw = 0;
								stack.pop_back();
								DISPATCH();
							}
						}
						Value b = pop();
						Value a = pop();
						if (!invokeBinaryDunder(a, b, "__int_divide__", "__r_int_divide__", line, col)) {
							try {
								stack.push_back(EvaluateConstBinaryAt(line, col, TokenType::FLOOR_DIV, a, b));
							} catch (const std::runtime_error &e) {
								throwOpError(e, line, col);
							}
						}
					}
					DISPATCH();
				}
				OP(OP_IMOD) : {
					bool goToMod = false;
					{
						Value b = pop();
						Value a = pop();
						if (!invokeInplaceDunder(a, b, "__modulo_eq__", line, col)) {
							stack.push_back(a);
							stack.push_back(b);
							goToMod = true;
						}
					}
					if (goToMod) {
						goto execute_op_mod;
					}
					DISPATCH();
				}
				OP(OP_MOD) : {
				execute_op_mod:
					{
						{ // int % int (non-zero divisor): same result as EvaluateConstBinary
							Value &fa = stack[stack.size() - 2];
							const Value &fb = stack.back();
							if (fa.type == ValueType::INT && fb.type == ValueType::INT && fb.iVal != 0 && fb.iVal != -1) {
								long long r = fa.iVal % fb.iVal;
								fa.iVal = (r != 0 && ((r ^ fb.iVal) < 0)) ? r + fb.iVal : r; // floored, like //
								fa.isConst = fa.isLocked = fa.isAddress = false, fa.fw = 0;
								stack.pop_back();
								DISPATCH();
							}
						}
						Value b = pop();
						Value a = pop();
						if (!invokeBinaryDunder(a, b, "__modulo__", "__r_modulo__", line, col)) {
							try {
								stack.push_back(EvaluateConstBinaryAt(line, col, TokenType::MOD, a, b));
							} catch (const std::runtime_error &e) {
								throwOpError(e, line, col);
							}
						}
					}
					DISPATCH();
				}
				OP(OP_IPOW) : {
					bool goToPow = false;
					{
						Value b = pop();
						Value a = pop();
						if (!invokeInplaceDunder(a, b, "__power_eq__", line, col)) {
							stack.push_back(a);
							stack.push_back(b);
							goToPow = true;
						}
					}
					if (goToPow) {
						goto execute_op_pow;
					}
					DISPATCH();
				}
				OP(OP_POW) : {
				execute_op_pow:
					{
						Value b = pop();
						Value a = pop();
						if (!invokeBinaryDunder(a, b, "__power__", "__r_power__", line, col)) {
							try {
								stack.push_back(EvaluateConstBinaryAt(line, col, TokenType::POW, a, b));
							} catch (const std::runtime_error &e) {
								throwOpError(e, line, col);
							}
						}
					}
					DISPATCH();
				}
				OP(OP_BITWISE_AND) : {
					{
						Value b = pop();
						Value a = pop();
						if (!invokeBinaryDunder(a, b, "__bit_and__", "__r_bit_and__", line, col)) {
							try {
								stack.push_back(EvaluateConstBinaryAt(line, col, TokenType::BITWISE_AND, a, b));
							} catch (const std::runtime_error &e) {
								throwOpError(e, line, col);
							}
						}
					}
					DISPATCH();
				}
				OP(OP_BITWISE_OR) : {
					{
						Value b = pop();
						Value a = pop();
						if (!invokeBinaryDunder(a, b, "__bit_or__", "__r_bit_or__", line, col)) {
							try {
								stack.push_back(EvaluateConstBinaryAt(line, col, TokenType::BITWISE_OR, a, b));
							} catch (const std::runtime_error &e) {
								throwOpError(e, line, col);
							}
						}
					}
					DISPATCH();
				}
				OP(OP_BITWISE_XOR) : {
					{
						Value b = pop();
						Value a = pop();
						if (!invokeBinaryDunder(a, b, "__bit_xor__", "__r_bit_xor__", line, col)) {
							try {
								stack.push_back(EvaluateConstBinaryAt(line, col, TokenType::BITWISE_XOR, a, b));
							} catch (const std::runtime_error &e) {
								throwOpError(e, line, col);
							}
						}
					}
					DISPATCH();
				}
				OP(OP_BITWISE_SHL) : {
					{
						Value b = pop();
						Value a = pop();
						if (!invokeBinaryDunder(a, b, "__bit_shl__", "__r_bit_shl__", line, col)) {
							try {
								stack.push_back(EvaluateConstBinaryAt(line, col, TokenType::BITWISE_SHL, a, b));
							} catch (const std::runtime_error &e) {
								throwOpError(e, line, col);
							}
						}
					}
					DISPATCH();
				}
				OP(OP_BITWISE_SHR) : {
					{
						Value b = pop();
						Value a = pop();
						if (!invokeBinaryDunder(a, b, "__bit_shr__", "__r_bit_shr__", line, col)) {
							try {
								stack.push_back(EvaluateConstBinaryAt(line, col, TokenType::BITWISE_SHR, a, b));
							} catch (const std::runtime_error &e) {
								throwOpError(e, line, col);
							}
						}
					}
					DISPATCH();
				}
				// --- Comparisons ---
				OP(OP_GT) : {
					{
						{ // numbers compare directly; lessValue is for everything else
							Value &fa = stack[stack.size() - 2];
							const Value &fb = stack.back();
							bool res, fast = true;
							if (fa.type == ValueType::INT && fb.type == ValueType::INT)
								res = fa.iVal > fb.iVal;
							else if (fa.type == ValueType::FLOAT && fb.type == ValueType::FLOAT)
								res = fa.fVal > fb.fVal;
							else
								fast = false;
							if (fast) {
								fa.type = ValueType::BOOL;
								fa.bVal = res;
								fa.isConst = fa.isLocked = fa.isAddress = false, fa.fw = 0;
								stack.pop_back();
								DISPATCH();
							}
						}
						Value b = pop();
						Value a = pop();
						if (!invokeBinaryDunder(a, b, "__greater__", "__less__", line, col)) {
							requireOrderable(a, b, line, col);
								bool result; if (!setOrder(a, b, 2, result)) result = orderLess(b, a, this->globals, this->methodResolver, this->importResolver);
							stack.push_back(Value::Bool(result));
						}
					}
					DISPATCH();
				}
				OP(OP_GTE) : {
					{
						{ // numbers compare directly; lessValue is for everything else
							Value &fa = stack[stack.size() - 2];
							const Value &fb = stack.back();
							bool res, fast = true;
							if (fa.type == ValueType::INT && fb.type == ValueType::INT)
								res = fa.iVal >= fb.iVal;
							else if (fa.type == ValueType::FLOAT && fb.type == ValueType::FLOAT)
								res = fa.fVal >= fb.fVal;
							else
								fast = false;
							if (fast) {
								fa.type = ValueType::BOOL;
								fa.bVal = res;
								fa.isConst = fa.isLocked = fa.isAddress = false, fa.fw = 0;
								stack.pop_back();
								DISPATCH();
							}
						}
						Value b = pop();
						Value a = pop();
						if (!invokeBinaryDunder(a, b, "__greater_eq__", "__less_eq__", line, col)) {
							requireOrderable(a, b, line, col);
								bool result; if (isNanValue(a) || isNanValue(b)) result = false; /* NaN: every ordering is false */ else if (!setOrder(a, b, 3, result)) result = !orderLess(a, b, this->globals, this->methodResolver, this->importResolver);
							stack.push_back(Value::Bool(result));
						}
					}
					DISPATCH();
				}
				OP(OP_LT) : {
					{
						{ // numbers compare directly; lessValue is for everything else
							Value &fa = stack[stack.size() - 2];
							const Value &fb = stack.back();
							bool res, fast = true;
							if (fa.type == ValueType::INT && fb.type == ValueType::INT)
								res = fa.iVal < fb.iVal;
							else if (fa.type == ValueType::FLOAT && fb.type == ValueType::FLOAT)
								res = fa.fVal < fb.fVal;
							else
								fast = false;
							if (fast) {
								fa.type = ValueType::BOOL;
								fa.bVal = res;
								fa.isConst = fa.isLocked = fa.isAddress = false, fa.fw = 0;
								stack.pop_back();
								DISPATCH();
							}
						}
						Value b = pop();
						Value a = pop();
						if (!invokeBinaryDunder(a, b, "__less__", "__greater__", line, col)) {
							requireOrderable(a, b, line, col);
								bool result; if (!setOrder(a, b, 0, result)) result = orderLess(a, b, this->globals, this->methodResolver, this->importResolver);
							stack.push_back(Value::Bool(result));
						}
					}
					DISPATCH();
				}
				OP(OP_LTE) : {
					{
						{ // numbers compare directly; lessValue is for everything else
							Value &fa = stack[stack.size() - 2];
							const Value &fb = stack.back();
							bool res, fast = true;
							if (fa.type == ValueType::INT && fb.type == ValueType::INT)
								res = fa.iVal <= fb.iVal;
							else if (fa.type == ValueType::FLOAT && fb.type == ValueType::FLOAT)
								res = fa.fVal <= fb.fVal;
							else
								fast = false;
							if (fast) {
								fa.type = ValueType::BOOL;
								fa.bVal = res;
								fa.isConst = fa.isLocked = fa.isAddress = false, fa.fw = 0;
								stack.pop_back();
								DISPATCH();
							}
						}
						Value b = pop();
						Value a = pop();
						if (!invokeBinaryDunder(a, b, "__less_eq__", "__greater_eq__", line, col)) {
							requireOrderable(a, b, line, col);
								bool result; if (isNanValue(a) || isNanValue(b)) result = false; /* NaN: every ordering is false */ else if (!setOrder(a, b, 1, result)) result = !orderLess(b, a, this->globals, this->methodResolver, this->importResolver);
							stack.push_back(Value::Bool(result));
						}
					}
					DISPATCH();
				}
				OP(OP_EQ) : {
					{
						Value b = pop();
						Value a = pop();
						if (!invokeBinaryDunder(a, b, "__equals__", "__equals__", line, col)) {
							stack.push_back(Value::Bool(a.looseEquals(b)));
						}
					}
					DISPATCH();
				}
				OP(OP_NEQ) : {
					{
						Value b = pop();
						Value a = pop();
						if (!invokeBinaryDunder(a, b, "__differs__", "__differs__", line, col)) {
							stack.push_back(Value::Bool(!(a.looseEquals(b))));
						}
					}
					DISPATCH();
				}
				OP(OP_STRICT_EQ) : {
					{
						Value b = pop();
						Value a = pop();
						if (!invokeBinaryDunder(a, b, "__identical__", "__identical__", line, col)) {
							stack.push_back(Value::Bool(a.strictEquals(b)));
						}
					}
					DISPATCH();
				}
				OP(OP_STRICT_NEQ) : {
					{
						Value b = pop();
						Value a = pop();
						if (!invokeBinaryDunder(a, b, "__distinct__", "__distinct__", line, col)) {
							stack.push_back(Value::Bool(!(a.strictEquals(b))));
						}
					}
					DISPATCH();
				}
				OP(OP_IS) : {
					{
						Value b = pop();
						Value a = pop();
						const Value &valA = (a.type == ValueType::REFERENCE && a.get_ptr_safe()) ? *(a.get_ptr_safe()) : a;
						const Value &valB = (b.type == ValueType::REFERENCE && b.get_ptr_safe()) ? *(b.get_ptr_safe()) : b;
						bool same = false;
						if (valA.type == ValueType::INSTANCE && valB.type == ValueType::CLASS) { // `e is IndexError`: is it an instance of that class (or a subclass)?
							auto *want = static_cast<ClassObject *>(valB.ref.get());
							for (auto *c : static_cast<InstanceObject *>(valA.ref.get())->klass->mro)
								same = same || c == want;
						} else if (valA.type == valB.type) {
							if (valA.ref != nullptr || valB.ref != nullptr) {
								same = (valA.ref.get() == valB.ref.get());
							} else {
								same = valA.strictEquals(valB);
							}
						}
						stack.push_back(Value::Bool(same));
					}
					DISPATCH();
				}
				OP(OP_IS_NOT) : {
					{
						Value b = pop();
						Value a = pop();
						const Value &valA = (a.type == ValueType::REFERENCE && a.get_ptr_safe()) ? *(a.get_ptr_safe()) : a;
						const Value &valB = (b.type == ValueType::REFERENCE && b.get_ptr_safe()) ? *(b.get_ptr_safe()) : b;
						bool same = false;
						if (valA.type == ValueType::INSTANCE && valB.type == ValueType::CLASS) { // `e is IndexError`: is it an instance of that class (or a subclass)?
							auto *want = static_cast<ClassObject *>(valB.ref.get());
							for (auto *c : static_cast<InstanceObject *>(valA.ref.get())->klass->mro)
								same = same || c == want;
						} else if (valA.type == valB.type) {
							if (valA.ref != nullptr || valB.ref != nullptr) {
								same = (valA.ref.get() == valB.ref.get());
							} else {
								same = valA.strictEquals(valB);
							}
						}
						stack.push_back(Value::Bool(!same));
					}
					DISPATCH();
				}
				OP(OP_XOR) : {
					{
						Value b = pop();
						Value a = pop();
						if (invokeBinaryDunder(a, b, "__xor__", "__r_xor__", line, col)) {
							DISPATCH_SCOPED();
						}
						stack.push_back(Value::Bool(truthyOf(a, line, col, globals, methodResolver, importResolver) != truthyOf(b, line, col, globals, methodResolver, importResolver)));
					}
					DISPATCH();
				}
				OP(OP_NXOR) : {
					{
						Value b = pop();
						Value a = pop();
						if (invokeBinaryDunder(a, b, "__nxor__", "__r_nxor__", line, col)) {
							DISPATCH_SCOPED();
						}
						stack.push_back(Value::Bool(truthyOf(a, line, col, globals, methodResolver, importResolver) == truthyOf(b, line, col, globals, methodResolver, importResolver)));
					}
					DISPATCH();
				}
				OP(OP_NAND) : {
					{
						Value b = pop();
						Value a = pop();
						if (invokeBinaryDunder(a, b, "__nand__", "__r_nand__", line, col)) {
							DISPATCH_SCOPED();
						}
						stack.push_back(Value::Bool(!(truthyOf(a, line, col, globals, methodResolver, importResolver) && truthyOf(b, line, col, globals, methodResolver, importResolver))));
					}
					DISPATCH();
				}
				OP(OP_NOR) : {
					{
						Value b = pop();
						Value a = pop();
						if (invokeBinaryDunder(a, b, "__nor__", "__r_nor__", line, col)) {
							DISPATCH_SCOPED();
						}
						stack.push_back(Value::Bool(!(truthyOf(a, line, col, globals, methodResolver, importResolver) || truthyOf(b, line, col, globals, methodResolver, importResolver))));
					}
					DISPATCH();
				}
				OP(OP_NOT) : {
					{
						Value v = pop();
						stack.push_back(Value::Bool(!truthyOf(v, line, col, globals, methodResolver, importResolver)));
					}
					DISPATCH();
				}
				OP(OP_BITWISE_NOT) : {
					{
						Value v = pop();
						if (v.type == ValueType::INSTANCE) {
							if (invokeUnaryDunder(v, "__invert__", line, col)) {
								DISPATCH_SCOPED();
							}
							throw TypeError("Unsupported operand type for !!: " + static_cast<InstanceObject *>(v.ref.get())->klass->name, line, col)
								.help("define __invert__ in the class");
						}
						if (v.type == ValueType::INT) {
							stack.push_back(Value::Int(~v.iVal));
						} else if (v.type == ValueType::BOOL) {
							stack.push_back(Value::Int(~(long long)v.bVal)); // a bool is 0/1, as in the binary bitwise operators
						} else if (v.type == ValueType::BIGINT) {
							stack.push_back(EvaluateConstBinaryAt(line, col, TokenType::MINUS, Value::Int(-1), v)); // ~v == -1 - v
						} else if (v.type == ValueType::FIXED) {
							try {
								stack.push_back(fixedBitNot(v));
							} catch (LangError &e) {
								if (e.line == 0) e.line = line, e.col = col;
								throw;
							}
						} else {
							throw TypeError("Bitwise NOT requires an integer", line, col);
						}
					}
					DISPATCH();
				}
				OP(OP_NEGATE) : {
					{
						Value v = pop();
						if (v.type == ValueType::REFERENCE && v.get_ptr_safe())
							v = *v.get_ptr_safe();
						if (v.type == ValueType::INSTANCE) {
							if (invokeUnaryDunder(v, "__negative__", line, col) || binaryDunderSlow(Value::Int(0), v, "__minus__", "__r_minus__", line, col)) { // __r_minus__(0) is the fallback
								DISPATCH_SCOPED();
							}
							throw TypeError("Unsupported operand type for unary -: " + static_cast<InstanceObject *>(v.ref.get())->klass->name, line, col)
								.help("define __negative__ in the class");
						}
						if (v.type == ValueType::INT) {
							if (v.iVal == LLONG_MIN)
								stack.push_back(BigIntObject::mul(Value::BigInt(v.iVal),
									Value::BigInt(-1)));
							else
								stack.push_back(Value::Int(-v.iVal));
						} else if (v.type == ValueType::BIGINT) {
							stack.push_back(BigIntObject::mul(v, Value::BigInt(-1)));
						} else if (v.type == ValueType::VECTOR) {
							auto *vec = static_cast<VectorObject *>(v.ref.get());
							vector<Value> res;
							res.reserve(vec->elements.size());
							for (const auto &el : vec->elements) {
								if (el.type == ValueType::INT) {
									if (el.iVal == LLONG_MIN)
										res.push_back(BigIntObject::mul(
											Value::BigInt(el.iVal), Value::BigInt(-1)));
									else
										res.push_back(Value::Int(-el.iVal));
								} else if (el.type == ValueType::BIGINT) {
									res.push_back(
										BigIntObject::mul(el, Value::BigInt(-1)));
								} else {
									res.push_back(Value::Float(-el.asFloat()));
								}
							}
							stack.push_back(Value::Vector(res));
						} else if (v.type == ValueType::FLOAT) {
							stack.push_back(Value::Float(-v.fVal)); // IEEE negation: -(0.0) is -0.0
						} else if (v.type == ValueType::BOOL) {
							stack.push_back(Value::Int(v.asBool() ? -1 : 0));
						} else if (v.type == ValueType::FIXED) {
							stack.push_back(fixedNegate(v)); // an unsigned or the minimum of a signed kind raises OverflowError (the catch below adds the position)
						} else
							throw TypeError("Unsupported operand type for unary -: " + (v.type == ValueType::NONE ? string("None") : string(typeName(v.type)) + "()"), line, col);
					}
					DISPATCH();
				}
				OP(OP_IS_IN) : {
					{
						Value rhs = pop(); // The container
						Value lhs = pop(); // The item
						if (!containerDunder(rhs, lhs, "__has__", "__lacks__", line, col)) {
							bool found = false;
							if (rhs.type == ValueType::STRING) {
								if (lhs.type == ValueType::STRING) {
									found = rhs.asString().find(lhs.asString()) != string::npos;
								}
							} else if (rhs.type == ValueType::BYTES) {
								found = bytesHas(rhs, lhs);
							} else if (rhs.type == ValueType::LIST) {
								auto *list = static_cast<ListObject *>(rhs.ref.get());
								for (const auto &item : list->elements) {
									if (item.strictEquals(lhs)) {
										found = true;
										break;
									}
								}
							} else if (rhs.type == ValueType::TUPLE || rhs.type == ValueType::VECTOR) {
								const auto &els = rhs.type == ValueType::TUPLE ? static_cast<TupleObject *>(rhs.ref.get())->elements
																							  : static_cast<VectorObject *>(rhs.ref.get())->elements;
								for (const auto &item : els) {
									if (item.strictEquals(lhs)) {
										found = true;
										break;
									}
								}
							} else if (rhs.type == ValueType::DICT) {
								auto *d = static_cast<DictObject *>(rhs.ref.get());
								found = d->items.count(lhs) > 0;
							} else if (rhs.type == ValueType::SET) {
								auto *s = static_cast<SetObject *>(rhs.ref.get());
								found = s->elements.count(lhs) > 0;
							} else if (rhs.type == ValueType::INSTANCE) { // no __has__: walk __traverse__ like list() and for do
								auto walked = traverseToList(rhs, globals, methodResolver, importResolver, line, col);
								if (walked.first)
									for (const auto &item : static_cast<ListObject *>(walked.second.ref.get())->elements)
										if (item.strictEquals(lhs)) {
											found = true;
											break;
										}
							} else if (rhs.type == ValueType::RANGE) {
								auto *rng = static_cast<RangeObject *>(rhs.ref.get());
								if (lhs.isNumber()) {
									double val = lhs.asFloat();
									bool inBounds =
										(rng->step > 0)
											? (val >= rng->start &&
												  (rng->endInclusive ? val <= rng->end : val < rng->end))
											: (val <= rng->start &&
												  (rng->endInclusive ? val >= rng->end : val > rng->end));
									if (inBounds && !rng->isFloat && lhs.type == ValueType::INT) {
										found = ((long long)(val - rng->start) % (long long)rng->step == 0);
									} else {
										found = inBounds;
									}
								}
							}
							stack.push_back(Value::Bool(found));
						}
					}
					DISPATCH();
				}
				OP(OP_IS_NOT_IN) : {
					{
						Value rhs = pop(); // The container
						Value lhs = pop(); // The item
						if (!containerDunder(rhs, lhs, "__lacks__", "__has__", line, col)) {
							bool found = false;
							if (rhs.type == ValueType::STRING) {
								if (lhs.type == ValueType::STRING) {
									found = rhs.asString().find(lhs.asString()) != string::npos;
								}
							} else if (rhs.type == ValueType::BYTES) {
								found = bytesHas(rhs, lhs);
							} else if (rhs.type == ValueType::LIST) {
								auto *list = static_cast<ListObject *>(rhs.ref.get());
								for (const auto &item : list->elements) {
									if (item.strictEquals(lhs)) {
										found = true;
										break;
									}
								}
							} else if (rhs.type == ValueType::TUPLE || rhs.type == ValueType::VECTOR) {
								const auto &els = rhs.type == ValueType::TUPLE ? static_cast<TupleObject *>(rhs.ref.get())->elements
																							  : static_cast<VectorObject *>(rhs.ref.get())->elements;
								for (const auto &item : els) {
									if (item.strictEquals(lhs)) {
										found = true;
										break;
									}
								}
							} else if (rhs.type == ValueType::DICT) {
								auto *d = static_cast<DictObject *>(rhs.ref.get());
								found = d->items.count(lhs) > 0;
							} else if (rhs.type == ValueType::SET) {
								auto *s = static_cast<SetObject *>(rhs.ref.get());
								found = s->elements.count(lhs) > 0;
							} else if (rhs.type == ValueType::INSTANCE) { // no __has__: walk __traverse__ like list() and for do
								auto walked = traverseToList(rhs, globals, methodResolver, importResolver, line, col);
								if (walked.first)
									for (const auto &item : static_cast<ListObject *>(walked.second.ref.get())->elements)
										if (item.strictEquals(lhs)) {
											found = true;
											break;
										}
							} else if (rhs.type == ValueType::RANGE) {
								auto *rng = static_cast<RangeObject *>(rhs.ref.get());
								if (lhs.isNumber()) {
									double val = lhs.asFloat();
									bool inBounds =
										(rng->step > 0)
											? (val >= rng->start &&
												  (rng->endInclusive ? val <= rng->end : val < rng->end))
											: (val <= rng->start &&
												  (rng->endInclusive ? val >= rng->end : val > rng->end));
									if (inBounds && !rng->isFloat && lhs.type == ValueType::INT) {
										found = ((long long)(val - rng->start) % (long long)rng->step == 0);
									} else {
										found = inBounds;
									}
								}
							}
							stack.push_back(Value::Bool(!found));
						}
					}
					DISPATCH();
				}
				OP(OP_BUILD_LIST_CONST) : { // Perf 1: `[1, 2, 3]` of plain numbers: one instruction instead of a push per element
					{
						uint16_t index = (uint16_t)((ip[0] << 8) | ip[1]);
						ip += 2;
						if (index >= currentChunk->constants.size() || currentChunk->constants[index].type != ValueType::LIST)
							throw RuntimeError("corrupt bytecode: list constant index out of range", line, col);
						auto list = std::make_shared<ListObject>();
						list->elements = static_cast<ListObject *>(currentChunk->constants[index].ref.get())->elements;
						stack.push_back(Value::FromExisting(list, ValueType::LIST));
					}
					DISPATCH();
				}
				OP(OP_IS_IN_CONST) : { // D149: `x is in [constants]`: the list / tuple / set is a constant of the chunk, read in place
					{
						uint16_t index = (uint16_t)((ip[0] << 8) | ip[1]);
						bool neg = ip[2] != 0;
						ip += 3;
						Value lhs = pop();
						if (index >= currentChunk->constants.size())
							throw RuntimeError("corrupt bytecode: constant index out of range", line, col);
						const Value &coll = currentChunk->constants[index];
						bool found = false;
						if (coll.type == ValueType::SET) {
							found = static_cast<SetObject *>(coll.ref.get())->elements.count(lhs) > 0;
						} else {
							const auto &els = coll.type == ValueType::LIST ? static_cast<ListObject *>(coll.ref.get())->elements : static_cast<TupleObject *>(coll.ref.get())->elements;
							Chunk::ConstSet *cs = nullptr;
							if (els.size() > 8 && lhs.type != ValueType::REFERENCE) {
								auto it = currentChunk->isInSets.find(index);
								if (it == currentChunk->isInSets.end()) {
									Chunk::ConstSet built;
									bool allInt = true, allStr = true;
									for (const auto &e : els) {
										allInt = allInt && e.type == ValueType::INT;
										allStr = allStr && e.type == ValueType::STRING;
									}
									if (allInt) {
										built.kind = 1;
										for (const auto &e : els) built.ints.insert(e.iVal);
									} else if (allStr) {
										built.kind = 2;
										for (const auto &e : els) built.strs.insert(e.asString());
									}
									it = currentChunk->isInSets.emplace(index, std::move(built)).first;
								}
								if (it->second.kind) cs = &it->second;
							}
							if (cs) { // a value of another kind than the list's is never found (strictEquals compares the kind too)
								long long bigSmall; // a BigInt that fits 64 bits is `===` to the int
								if (cs->kind == 1) found = lhs.type == ValueType::INT ? cs->ints.count(lhs.iVal) > 0 : lhs.type == ValueType::BIGINT && static_cast<BigIntObject *>(lhs.ref.get())->fitsInt64(bigSmall) && cs->ints.count(bigSmall) > 0;
								else found = lhs.type == ValueType::STRING && cs->strs.count(lhs.asString());
							} else {
								for (const auto &item : els)
									if (item.strictEquals(lhs)) {
										found = true;
										break;
									}
							}
						}
						stack.push_back(Value::Bool(found != neg));
					}
					DISPATCH();
				}
				OP(OP_LOOP) : {
					{
						uint8_t hi = *ip++;
						uint8_t lo = *ip++;
						uint16_t offset = (uint16_t)((hi << 8) | lo);
						ip -= offset;
						YLANG_BACKEDGE_TICK(false);
						if (g_hot.gcAllocCount > 50000 && !g_vmGcOff && taskCtx().activeVMs.size() == 1 && (!g_concGcSafe || g_concGcSafe()) && !isCTLE) {
							gc_collect();
						}
					}
					DISPATCH();
				}
				OP(OP_DEFINE_VAR) : {
					{
						size_t nameIndex = wideName(ip);
						uint8_t flags = *ip++;
						string name = currentChunk->constants[nameIndex].asString();
						Value val = pop();
#ifdef VM_DEBUG_MODE
						if (DEBUGGER_MODE_IS_ENABLED)
							val.__DEBUGGING__NAME__ = name;
#endif
						bool isConst = (flags & 0x01) != 0;
						bool isLocked = (flags & 0x02) != 0;
						if ((flags & 0x20) && (val.type == ValueType::FUNCTION || val.type == ValueType::NATIVE_FUNCTION || val.type == ValueType::OVERLOAD || val.type == ValueType::CLASS)) {
							isConst = true; // a named import of a function or a class
							if (globals->exists(name) && !globals->lookup(name).alias)
								globals->lookup(name).isConst = true;
						}
						if (globals->exists(name)) {
							Value existing = globals->get(name);
							bool identical = false;
							if (existing.ref != nullptr && val.ref != nullptr) {
								identical = (existing.ref.get() == val.ref.get());
							} else if (existing.type == val.type) {
								if (existing.type == ValueType::FLOAT)
									identical = (existing.fVal == val.fVal);
								else if (existing.type == ValueType::INT)
									identical = (existing.iVal == val.iVal);
								else if (existing.type == ValueType::BOOL)
									identical = (existing.bVal == val.bVal);
								else if (existing.type == ValueType::NONE)
									identical = true;
							}
							if (identical) {
								goto skip_define;
							}
							if (existing.type == ValueType::CLASS) // its instances point at it
								throw NameError("Cannot redefine class '" + name + "'", line, col);
						}
						if (val.type == ValueType::FUNCTION || val.type == ValueType::NATIVE_FUNCTION) {
							if (globals->exists(name)) {
								Value existing = globals->get(name);
								if (val.type == ValueType::FUNCTION) { // same parameter list twice: silent replacement hides a mistake
									auto sameSig = [&](const Value &o) {
										if (o.type != ValueType::FUNCTION)
											return false;
										auto &a = static_cast<FunctionObject *>(o.ref.get())->params;
										auto &b = static_cast<FunctionObject *>(val.ref.get())->params;
										if (a.size() != b.size())
											return false;
										for (size_t k = 0; k < a.size(); k++)
											if (a[k].type != b[k].type || a[k].isVariadic != b[k].isVariadic || a[k].isKwargs != b[k].isKwargs ||
												 (a[k].spec ? a[k].spec->str() : "") != (b[k].spec ? b[k].spec->str() : ""))
												return false;
										return true;
									};
									bool dup = sameSig(existing);
									if (existing.type == ValueType::OVERLOAD)
										for (auto &o : static_cast<OverloadObject *>(existing.ref.get())->overloads)
											dup = dup || sameSig(o);
									if (dup)
									{
										NameError dupErr("Function '" + name.substr(0, name.find('@')) + "' is already defined with the same parameters", line, col);
										dupErr.kindDoc = "a function was defined twice with the same parameters";
										throw dupErr;
									}
								}
								if (existing.type == ValueType::FUNCTION || existing.type == ValueType::NATIVE_FUNCTION) {
									auto ovObj = std::make_shared<OverloadObject>(existing);
									ovObj->overloads.push_back(val);
									Value ovVal;
									ovVal.type = ValueType::OVERLOAD;
									ovVal.ref = ovObj;
									globals->set(name, ovVal, isLocked, isConst);
								} else if (existing.type == ValueType::OVERLOAD) {
									auto *ov = static_cast<OverloadObject *>(existing.ref.get());
									ov->overloads.push_back(val);
								} else {
									globals->set(name, val, isLocked, isConst);
								}
							} else {
								globals->set(name, val, isLocked, isConst);
							}
						} else {
							if (flags & 0x20)
								globals->set(name, val, isLocked, isConst);
							else
								globals->declare(name, val, isLocked, isConst);
						}
					}
				skip_define:;
					DISPATCH();
				}
				OP(OP_GET_VAR) : {
					{
						size_t nameIndex = wideName(ip);
						auto &cache = currentChunk->globalCache;
						if (cache.size() <= nameIndex)
							cache.resize(currentChunk->constants.size());
						Chunk::GlobalSlot &slot = cache[nameIndex];
						if (!slot.var || slot.shape != g_envShape || slot.env != globals.get()) {
							string name = currentChunk->constants[nameIndex].asString();
							if (!globals->exists(name))
								throw undefinedName(name, globals.get(), line, col);
							slot = {&globals->lookup(name), g_envShape, globals.get()};
						}
						Var &v = *slot.var;
						if (v.alias)
							push(*v.alias);
						else
							push(v.value);
					}
					DISPATCH();
				}
				OP(OP_JUMP_IF_FALSE) : {
					{
						uint8_t hi = *ip++;
						uint8_t lo = *ip++;
						uint16_t offset = (uint16_t)((hi << 8) | lo);
						const Value &val = stack.back();
						if (val.type == ValueType::BOOL) {
							if (!val.bVal)
								ip += offset;
							DISPATCH();
						}
						bool truthy = val.isTruthy();
						if (val.type == ValueType::INSTANCE) {
							auto dunder = tryCastDunder(val, "__to_bool__", line, col, globals, methodResolver, importResolver);
							if (dunder.first) {
								truthy = dunder.second.isTruthy();
							}
						}
						if (!truthy) {
							ip += offset;
						}
					}
					DISPATCH();
				}
				OP(OP_JUMP_IF_NOT_OBJECT) : {
					{
						uint8_t hi = *ip++;
						uint8_t lo = *ip++;
						if (stack.back().type != ValueType::INSTANCE)
							ip += (hi << 8) | lo;
					}
					DISPATCH();
				}
				OP(OP_JUMP) : {
					{
						uint8_t hi = *ip++;
						uint8_t lo = *ip++;
						uint16_t offset = (uint16_t)((hi << 8) | lo);
						ip += offset;
					}
					DISPATCH();
				}
				OP(OP_UNPACK_DICT) : {
					{
						Value v = pop();
						if (v.type == ValueType::LIST || v.type == ValueType::TUPLE) { // `for i, x in enumerate(l)`: a sequence of pairs
							const auto &els = v.type == ValueType::LIST ? static_cast<ListObject *>(v.ref.get())->elements : static_cast<TupleObject *>(v.ref.get())->elements;
							auto keys = std::make_shared<ListObject>(), vals = std::make_shared<ListObject>();
							keys->elements.reserve(els.size());
							vals->elements.reserve(els.size());
							for (const Value &e : els) {
								if (e.type != ValueType::TUPLE && e.type != ValueType::LIST)
									throw TypeError("Cannot unpack " + string(typeName(e.type)) + "() into two variables (expected pairs)", line, col);
								const auto &pr = e.type == ValueType::LIST ? static_cast<ListObject *>(e.ref.get())->elements : static_cast<TupleObject *>(e.ref.get())->elements;
								if (pr.size() != 2)
									throw TypeError("Cannot unpack a " + std::to_string(pr.size()) + "-element pair into two variables", line, col);
								const bool tp = e.type == ValueType::TUPLE;
								keys->elements.push_back(tp ? untupled(pr[0]) : pr[0]);
								vals->elements.push_back(tp ? untupled(pr[1]) : pr[1]);
							}
							const bool cv = isConstView(v);
							stack.push_back(Value::FromExisting(std::move(keys), ValueType::LIST));
							stack.push_back(Value::FromExisting(std::move(vals), ValueType::LIST));
							stack[stack.size() - 1].isConst = stack[stack.size() - 2].isConst = cv; // the loop sees a const container
							DISPATCH_SCOPED();
						}
						if (v.type != ValueType::DICT) {
							throw TypeError("Cannot unpack a " + string(typeName(v.type)) + "() into two variables (needs a dict or a list of pairs)", line, col);
						}
						auto dict = static_cast<DictObject *>(v.ref.get());
						auto keys = std::make_shared<ListObject>();
						auto vals = std::make_shared<ListObject>();
						const bool own = keepsKeys(ip);
						for (const auto &pair : dict->items) {
							keys->elements.push_back(own ? dictKeyOut(pair.first) : pair.first);
							vals->elements.push_back(pair.second);
						}
						const bool cv = isConstView(v);
						stack.push_back(Value::List(keys->elements));
						stack.push_back(Value::List(vals->elements));
						stack[stack.size() - 1].isConst = stack[stack.size() - 2].isConst = cv;
					}
					DISPATCH();
				}
				OP(OP_UNPACK_STREAMS) : { // `for a, b, c in triples`: like UNPACK_DICT on a sequence of pairs, for any number of variables
					{
						const size_t n = *ip++;
						Value v = pop();
						if (v.type != ValueType::LIST && v.type != ValueType::TUPLE)
							throw TypeError("Cannot unpack a " + string(typeName(v.type)) + "() into " + std::to_string(n) + " loop variables (needs a list of tuples)", line, col);
						const auto &els = v.type == ValueType::LIST ? static_cast<ListObject *>(v.ref.get())->elements : static_cast<TupleObject *>(v.ref.get())->elements;
						std::vector<std::shared_ptr<ListObject>> parts;
						for (size_t k = 0; k < n; k++) {
							parts.push_back(std::make_shared<ListObject>());
							parts.back()->elements.reserve(els.size());
						}
						for (const Value &e : els) {
							if (e.type != ValueType::TUPLE && e.type != ValueType::LIST)
								throw TypeError("Cannot unpack " + string(typeName(e.type)) + "() into " + std::to_string(n) + " loop variables (expected a tuple)", line, col);
							const auto &row = e.type == ValueType::LIST ? static_cast<ListObject *>(e.ref.get())->elements : static_cast<TupleObject *>(e.ref.get())->elements;
							if (row.size() != n)
								throw TypeError("Cannot unpack a " + std::to_string(row.size()) + "-element " + typeName(e.type) + " into " + std::to_string(n) + " loop variables", line, col);
							for (size_t k = 0; k < n; k++)
								parts[k]->elements.push_back(e.type == ValueType::TUPLE ? untupled(row[k]) : row[k]);
						}
						const bool cv = isConstView(v);
						for (auto &p : parts) {
							stack.push_back(Value::FromExisting(std::move(p), ValueType::LIST));
							stack.back().isConst = cv;
						}
					}
					DISPATCH();
				}
				OP(OP_UNPACK_DICT_REF) : {
					{
						Value v = pop();
						if (v.type != ValueType::DICT)
							throw TypeError("Cannot unpack a " + string(typeName(v.type)) + "() into two variables with '@' (only a dict gives references; a list of pairs is a copy)", line, col);
						bool constDict = isConstView(v);
						auto dictPtr = std::static_pointer_cast<DictObject>(v.ref);
						auto keys = std::make_shared<ListObject>();
						auto vals = std::make_shared<ListObject>();
						for (const auto &pair : dictPtr->items) {
							keys->elements.push_back(pair.first);
							Value r = Value::FromExisting(std::make_shared<DictRefObject>(dictPtr, pair.first), ValueType::REFERENCE);
							constPlace(r, constDict);
							vals->elements.push_back(r);
						}
						stack.push_back(Value::List(keys->elements));
						stack.push_back(Value::List(vals->elements));
					}
					DISPATCH();
				}
				OP(OP_SET_VAR) : {
					{
						size_t nameIndex = wideName(ip);
						string name = currentChunk->constants[nameIndex].asString();
						Value val = stack.back();
#ifdef VM_DEBUG_MODE
						if (DEBUGGER_MODE_IS_ENABLED)
							val.__DEBUGGING__NAME__ = name;
#endif
						if (!globals->exists(name))
							throw undefinedName(name, globals.get(), line, col);
						Var &v = globals->lookup(name);
						if (v.value.type == ValueType::CLASS && !v.alias && !v.isConst) // its instances point at it
							throw NameError("Cannot reassign class '" + name + "'", line, col);
						if (val.type == ValueType::REFERENCE && v.isConst) // `let const g = @x`, then `g = @y`
							throw ConstError((v.alias || v.value.type == ValueType::REFERENCE ? "Cannot assign to const reference '" : "Cannot assign to const variable '") + name + "'", line, col);
						checkRefLoop(val, &v.value, line, col);
						if (val.type == ValueType::REFERENCE && val.ref && val.ref->type == ValueType::REFERENCE) {
							v.alias = nullptr; // keep the reference object: it knows when its target dies
							bool l = v.value.isLocked;
							pointAgain(v.value, val, line, col);
							v.value.isLocked = l;
						} else if (val.type == ValueType::REFERENCE) {
							v.alias = val.ptr;
							v.value.ref = val.ref;
						} else if (v.alias) {
							Value *target = v.alias;
							if (target->isConst)
								throw ConstError("Cannot assign to const variable '" +
														  name + "' via reference",
									line, col);
							if (!refTakes(v.value, val))
								checkRefWrite(v.value, val, line, col);
							if (target->isLocked && lockForbids(v.value, *target, val)) {
								throw TypeError(
									"Cannot change type of locked variable '" + name +
										"' via reference",
									line, col);
							}
							val.isConst = target->isConst; // flags first: the store may run a __destruct__ that frees the slot (an element of a list it empties)
							val.isLocked = target->isLocked;
							*target = val;
						} else if (v.value.type == ValueType::REFERENCE && v.value.ref && v.value.ref->type == ValueType::REFERENCE && val.type != ValueType::REFERENCE) {
							// a global that holds a reference object (`let r = @xs[0]` at the top level): a plain value is written through it,
							// as for a local; through a dead reference it is dropped
							if (v.value.isConst)
								throw ConstError("Cannot assign to const reference '" + name + "'", line, col);
							Value *target = v.value.get_ptr_safe();
							if (!target)
								throw RuntimeError("Null pointer dereference.", line, col);
							if (target->isConst)
								throw ConstError("Cannot assign to const variable '" + name + "' via reference", line, col);
							if (!refTakes(v.value, val))
								checkRefWrite(v.value, val, line, col);
							if ((target->isLocked || v.value.isLocked) && lockForbids(v.value, *target, val))
								throw TypeError("Cannot change type of locked variable '" + name + "' via reference", line, col);
							val.isConst = target->isConst;
							val.isLocked = target->isLocked;
							*target = val;
						} else {
							if (v.isConst)
								throw ConstError(
									"Cannot assign to const variable '" + name + "'",
									line, col);
							if (v.isLocked && v.value.type != val.type)
								throw TypeError(
									"Cannot change type of locked variable '" + name +
										"'",
									line, col);
							v.value = val;
						}
					}
					DISPATCH();
				}
				OP(OP_DEFINE_REF) : {
					{
						size_t nameIdx = wideName(ip);
						string newVarName =
							currentChunk->constants[nameIdx].asString();
						OpCode subOp = refTargetOp(ip);
						if (subOp == OpCode::OP_REF_VAR) {
							string targetName =
								currentChunk->constants[wideName(ip)].asString();
							if (!globals->exists(targetName))
								throw undefinedName(targetName, globals.get(), line, col);
							Var &targetVar = globals->lookup(targetName);
							Var aliasVar;
							if (targetVar.alias)
								aliasVar.alias = targetVar.alias;
							else if (targetVar.value.type == ValueType::REFERENCE && targetVar.value.get_ptr_safe())
								aliasVar.value = targetVar.value; // the target is a reference itself: share it
							else // a reference object that knows when `delete g` killed the name
								aliasVar.value = Value::FromExisting(std::make_shared<VarRefObject>(globals, targetName), ValueType::REFERENCE);
							globals->vars[newVarName] = aliasVar;
						} else if (subOp == OpCode::OP_REF_INDEX) {
							Value index = pop();
							Value base = pop();
							if (base.type == ValueType::LIST) {
								auto *list = static_cast<ListObject *>(base.ref.get());
								long long i = index.asInt();
								if (i < 0)
									i += (long long)list->elements.size();
								if (i < 0 || i >= (long long)list->elements.size())
									throw IndexError("List index out of range", line, col);
								// RefObject instead of raw pointer: survives list reallocation
								Var aliasVar;
								aliasVar.value = Value::FromExisting(std::make_shared<ListRefObject>(std::static_pointer_cast<ListObject>(base.ref), (int)i), ValueType::REFERENCE);
								constPlace(aliasVar.value, base.isConst);
								globals->vars[newVarName] = aliasVar;
							} else if (base.type == ValueType::DICT) { // the same references OP_REF_INDEX makes
								auto dictObj = std::static_pointer_cast<DictObject>(base.ref);
								if (dictObj->items.find(index) == dictObj->items.end())
									throw KeyError("Cannot take a reference to a missing dictionary key", line, col);
								Var aliasVar;
								aliasVar.value = Value::FromExisting(std::make_shared<DictRefObject>(dictObj, index), ValueType::REFERENCE);
								constPlace(aliasVar.value, base.isConst);
								globals->vars[newVarName] = aliasVar;
							} else if (base.type == ValueType::VECTOR) {
								auto *vec = static_cast<VectorObject *>(base.ref.get());
								long long i = index.asInt();
								if (i < 0)
									i += (long long)vec->elements.size();
								if (i < 0 || i >= (long long)vec->elements.size())
									throw IndexError("Vector index out of range", line, col);
								Var aliasVar;
								aliasVar.value = Value::FromExisting(std::make_shared<VectorRefObject>(base.ref, (int)i), ValueType::REFERENCE);
								constPlace(aliasVar.value, base.isConst);
								globals->vars[newVarName] = aliasVar;
							} else {
								throw OwnershipError("Cannot take reference of this type (" + typeSpecName(base.type) + " elements cannot be referenced)", line, col);
							}
						}
					}
					DISPATCH();
				}
				OP(OP_SET_REF) : {
					{
						size_t nameIdx = wideName(ip);
						string varName = currentChunk->constants[nameIdx].asString();
						if (!globals->exists(varName))
							throw undefinedName(varName, globals.get(), line, col);
						OpCode subOp = refTargetOp(ip);
						if (subOp == OpCode::OP_REF_VAR) {
							string target = currentChunk->constants[wideName(ip)].asString();
							if (!globals->exists(target))
								throw undefinedName(target, globals.get(), line, col);
							Var &targetVar = globals->lookup(target);
							Var &me = globals->vars[varName];
							if (targetVar.alias)
								me.alias = targetVar.alias;
							else {
								me.alias = nullptr;
								if (targetVar.value.type == ValueType::REFERENCE && targetVar.value.get_ptr_safe())
									me.value = targetVar.value;
								else
									me.value = Value::FromExisting(std::make_shared<VarRefObject>(globals, target), ValueType::REFERENCE);
							}
						}
					}
					DISPATCH();
				}
				OP(OP_COLON) : {
					{
						Value v = pop();
						Value k = pop();
						vector<std::pair<Value, Value>> p;
						p.push_back({k, v});
						stack.push_back(Value::Paired(p));
					}
					DISPATCH();
				}
				OP(OP_TO_STREAM) : {
					{
						Value v = pop();
						if (v.type == ValueType::INSTANCE) {
							auto dunder = tryCastDunder(v, "__traverse__", line, col, this->globals, this->methodResolver, this->importResolver);
							if (dunder.first) {
								ValueType rt = dunder.second.type;
								if (rt != ValueType::LIST && rt != ValueType::SET && rt != ValueType::TUPLE && rt != ValueType::STRING && rt != ValueType::VECTOR && rt != ValueType::RANGE && rt != ValueType::INSTANCE)
									throw TypeError("__traverse__ must return a list, tuple, set, string, vector, range or an iterator object", line, col);
								stack.push_back(dunder.second);
							} else {
								stack.push_back(prepareIterable(v, line, col));
							}
						} else {
							stack.push_back(prepareIterable(v, line, col, keepsKeys(ip)));
						}
					}
					DISPATCH();
				}
				OP(OP_FOR_ITER) : {
					{
						uint8_t *jumpOffsetAddr = ip;
						uint16_t offset = (uint16_t)((jumpOffsetAddr[0] << 8) | jumpOffsetAddr[1]);
						ip += 2;
						uint8_t count = *ip++;
						uint8_t refMask = *ip++, constMask = *ip++;
						Value &indexVal = stack.back();
						if (indexVal.type != ValueType::INT)
							throw InternalError("for-each loop counter is not an int", line, col);
						long long stepCount = indexVal.iVal;
						if (stepCount < 0) { // `skip -n` past the start: begin again at the first element
							stepCount = 0;
							indexVal.iVal = 0;
						}
						if (count == 1 && !(refMask & 1)) { // one loop variable over a range or a list: the same steps as below, without the temporary vector
							Value &one = stack[stack.size() - 2];
							if (one.type == ValueType::RANGE) {
								auto *r = static_cast<RangeObject *>(one.ref.get());
								double current = r->start + (r->step * (double)stepCount);
								bool inBounds = (r->step > 0)
														 ? (r->endInclusive ? current <= r->end : current < r->end)
														 : (r->endInclusive ? current >= r->end : current > r->end);
								if (!inBounds) {
									ip = jumpOffsetAddr + 2 + offset;
									DISPATCH();
								}
								indexVal.iVal++; // before the push: it may move the stack
								Value &v = stack.emplace_back(); // built in place: a local value would need its destructor on every turn of the loop
								if (r->isFloat) {
									v.type = ValueType::FLOAT;
									v.fVal = current;
								} else {
									v.type = ValueType::INT;
									v.iVal = (long long)current;
								}
								v.isConst = constMask & 1;
								DISPATCH();
							}
							if (one.type == ValueType::LIST) {
								auto *list = static_cast<ListObject *>(one.ref.get());
								if (stepCount >= (long long)list->elements.size()) {
									ip = jumpOffsetAddr + 2 + offset;
									DISPATCH();
								}
								const Value &el = list->elements[stepCount];
								if (!el.ref && el.type != ValueType::REFERENCE) { // a scalar: nothing to copy but the value (and nothing to share: it never brings the const mark of its tuple)
									indexVal.iVal++;
									Value &v = stack.emplace_back(el);
									v.isLocked = false;
									v.isConst = constMask & 1;
									DISPATCH();
								}
								{ // a block of its own: DISPATCH() is a computed goto, it runs no destructors
									Value v = el;
									const bool keepConst = constInstance(v, isConstView(one));
									if (!(refMask & 0x80) && v.type != ValueType::REFERENCE) {
										if (v.ref)
											v = shallowCopy(v);
										v.isLocked = false;
										v.isConst = false;
										if (v.type == ValueType::INSTANCE) {
											const void *before = v.ref.get();
											bindCopyHook(v, line, col); // the loop variable is a bound copy: __copy__ runs (ruling 3, 2026-12-14)
											if (keepConst && v.ref.get() == before)
												v.frozen = true;
										}
									} else if (keepConst && v.type == ValueType::INSTANCE)
										v.frozen = true;
									if (constMask & 1) {
										v.isConst = true;
										if (v.type == ValueType::REFERENCE)
											v.frozen = false;
									}
									stack.back().iVal++; // (the loop counter is on top; a __copy__ above may have moved the stack, so indexVal can dangle)
									stack.push_back(std::move(v));
								}
								DISPATCH();
							}
						}
						bool valid = true;
						vector<Value> nextValues;
						unsigned streamConst = 0, tupleStream = 0; // bit i: the i-th stream is a const container / a tuple
						for (int i = 0; i < count && i < 32; i++) {
							const Value &st = stack[stack.size() - 1 - count + i];
							if (isConstView(st) && st.type != ValueType::TUPLE)
								streamConst |= 1u << i;
							if (st.type == ValueType::TUPLE)
								tupleStream |= 1u << i;
						}
						for (int i = 0; i < count; i++) {
							int stackPos = (int)stack.size() - 1 - count + i;
							Value &stream = stack[stackPos];
							std::shared_ptr<HeapObject> owner = stream.ref;
							if ((refMask & (1u << i)) && (stream.type == ValueType::STRING || stream.type == ValueType::RANGE || stream.type == ValueType::SET || stream.type == ValueType::BYTES)) // there is no stored element to write to: the write would be silently lost
								throw TypeError(std::string("Cannot loop by reference over a ") + typeName(stream.type) + "(): its items are not stored places", line, col)
									.help("loop without @, or loop over a list");
							if (stream.type == ValueType::LIST) {
								auto *list = static_cast<ListObject *>(stream.ref.get());
								if (stepCount >= (long long)list->elements.size()) {
									valid = false;
									break;
								}
								Value hookedRef;
								if ((refMask & (1u << i)) && list->elements[stepCount].type == ValueType::INSTANCE && bindRefHook(list->elements[stepCount], hookedRef, line, col))
									nextValues.push_back(hookedRef); // `for @x in xs` of objects with __ref__: the hook's result is the loop variable (ruling 3, 2026-12-14)
								else if (refMask & (1u << i)) { // index-based: survives the list growing, raises ReferenceError once the element is gone
									nextValues.push_back(Value::FromExisting(std::make_shared<ListRefObject>(std::static_pointer_cast<ListObject>(stream.ref), (int)stepCount), ValueType::REFERENCE));
									constPlace(nextValues.back(), streamConst & (1u << i)); // the elements of a const list are const, like `@xs[0]`
								} else
									nextValues.push_back(list->elements[stepCount]);
							} else if (stream.type == ValueType::TUPLE) {
								auto *tuple = static_cast<TupleObject *>(stream.ref.get());
								if (stepCount >= (long long)tuple->elements.size()) {
									valid = false;
									break;
								}
								nextValues.push_back(tuple->elements[stepCount]);
							} else if (stream.type == ValueType::SET) {
								auto *s = static_cast<SetObject *>(stream.ref.get());
								std::vector<Value> snapshot(s->elements.begin(), s->elements.end());
								stream = Value::List(snapshot);
								owner = stream.ref;
								auto *list = static_cast<ListObject *>(stream.ref.get());
								if (stepCount >= (long long)list->elements.size()) {
									valid = false;
									break;
								}
								nextValues.push_back(list->elements[stepCount]); // a snapshot: nothing to refer back to
							} else if (stream.type == ValueType::BYTES) {
								const auto &d = bytesOf(stream);
								if (stepCount >= (long long)d.size()) {
									valid = false;
									break;
								}
								nextValues.push_back(Value::Fixed(FW_U8, d[stepCount]));
							} else if (stream.type == ValueType::STRING) {
								const string &s = stream.asString(); // no copy per step: `for ch in s` must not be quadratic
								if (stepCount >= (long long)s.length()) {
									valid = false;
									break;
								}
								nextValues.push_back(Value::String(string(1, s[stepCount])));
							} else if (stream.type == ValueType::VECTOR) {
								auto *vec = static_cast<VectorObject *>(stream.ref.get());
								if (stepCount >= (long long)vec->elements.size()) {
									valid = false;
									break;
								}
								if (refMask & (1u << i)) {
									nextValues.push_back(Value::FromExisting(std::make_shared<VectorRefObject>(owner, (int)stepCount), ValueType::REFERENCE));
									constPlace(nextValues.back(), streamConst & (1u << i));
								} else
									nextValues.push_back(vec->elements[stepCount]);
							} else if (stream.type == ValueType::RANGE) {
								auto *r = static_cast<RangeObject *>(stream.ref.get());
								double current = r->start + (r->step * (double)stepCount);
								bool inBounds = (r->step > 0)
														 ? (r->endInclusive ? current <= r->end : current < r->end)
														 : (r->endInclusive ? current >= r->end : current > r->end);
								if (!inBounds) {
									valid = false;
									break;
								}
								if (r->isFloat)
									nextValues.push_back(Value::Float(current));
								else
									nextValues.push_back(Value::Int((long long)current));
							} else if (stream.type == ValueType::INSTANCE) {
								auto *inst = static_cast<InstanceObject *>(stream.ref.get());
								ClassObject *cls = inst->klass;
								ClassObject::MethodInfo *advMethod = nullptr;
								for (auto *ancestor : cls->mro) {
									if (ancestor->methods.count("__advance__")) {
										advMethod = &ancestor->methods["__advance__"];
										break;
									}
								}
								if (advMethod) {
									Value classObjVal;
									classObjVal.type = ValueType::CLASS;
									classObjVal.ref = std::shared_ptr<HeapObject>(cls, [](HeapObject *) {});
									const Value args[] = {stream, classObjVal, Value::Int(stepCount)};
									try {
										nextValues.push_back(callNested(globals, methodResolver, importResolver, advMethod->func, args, 3, line, col));
									} catch (const LangError &e) {
										if (e.type == "IteratorError") {
											valid = false;
										} else {
											throw;
										}
									}
								} else {
									throw TypeError("Iterator object missing '__advance__' method", line, col);
								}
							} else {
								throw TypeError("Unsupported stream type in iterator", line, col);
							}
						}
						if (valid) {
							for (size_t i = 0; i < nextValues.size(); i++) {
								Value &v = nextValues[i];
								const bool keepConst = i < 32 && constInstance(v, streamConst & (1u << i), i < 32 && (tupleStream & (1u << i)));
								// `for v in l` binds a copy, like a plain parameter; `@v` aliases; comprehensions (0x80) only read
								if (!(refMask & (1u << i)) && !(refMask & 0x80) && v.type != ValueType::REFERENCE) {
									v = shallowCopy(v);
									v.isLocked = false;
									v.isConst = false;
									if (v.type == ValueType::INSTANCE) { // `for i, p in pairs`: every loop variable is a bound copy, __copy__ runs (ruling 2026-12-14, 27 Dec 2026)
										const void *before = v.ref.get();
										bindCopyHook(v, line, col);
										if (v.ref.get() != before)
											goto keepConstDone;
									}
								}
								else if ((refMask & 0x80) && (!v.ref || v.type == ValueType::BIGINT) && v.type != ValueType::REFERENCE)
									v.isConst = v.isLocked = false; // a comprehension shares lists and texts with their place; a number is a value of its own
								if (keepConst && v.type == ValueType::INSTANCE)
									v.frozen = true;
							keepConstDone:;
								if (constMask & (1u << i)) {
									v.isConst = true;
									if (v.type == ValueType::REFERENCE)
										v.frozen = false;
								}
								stack.push_back(v);
							}
							stack[stack.size() - 1 - count].iVal++;
						} else {
							ip = jumpOffsetAddr + 2 + offset;
						}
					}
					DISPATCH();
				}
				OP(OP_SKIP_ITER) : {
					{
						uint8_t slot = *ip++;
						Value amount = pop();
						if (amount.type == ValueType::BIGINT)
							throw ValueError("skip amount is too large (it must fit a 64-bit int)", line, col);
						if (amount.type != ValueType::INT)
							throw TypeError("skip amount must be an int, got " + string(typeName(amount.type)) + "()", line, col);
						long long skipN = amount.asInt();
						if (skipN == 0)
							throw ValueError("skip amount must not be 0", line, col);
						if (__builtin_sub_overflow(skipN, 1LL, &skipN)) // `skip n` ends the round and skips n - 1 more elements
							skipN = LLONG_MIN;
						int absoluteSlot = frame->basePointer + slot;
						if ((size_t)absoluteSlot >= stack.size())
							throw IndexError("Skip iterator slot out of bounds", line,
								col);
						if (stack[absoluteSlot].type != ValueType::INT)
							throw InternalError("skip target is not a for-each loop counter", line, col);
						if (__builtin_add_overflow(stack[absoluteSlot].iVal, skipN, &stack[absoluteSlot].iVal)) // saturate: a wrapped counter never ends the loop
							stack[absoluteSlot].iVal = skipN > 0 ? LLONG_MAX - 1 : LLONG_MIN;
						else if (stack[absoluteSlot].iVal == LLONG_MAX)
							stack[absoluteSlot].iVal = LLONG_MAX - 1; // the loop's own ++ must not wrap either
					}
					DISPATCH();
				}
				OP(OP_BUILD_SLICE) : {
					{
						Value step = pop();
						Value end = pop();
						Value start = pop();
						stack.push_back(buildSlice(std::move(start), std::move(end), std::move(step), line, col));
					}
					DISPATCH();
				}
				// CONTAINERS
				OP(OP_BUILD_LIST) : {
					{
						uint8_t count = *ip++;
						auto list = std::make_shared<ListObject>();
						if (stack.size() < count)
							throw EmptyContainerError(
								"Stack underflow during list build", line, col);
						list->elements.resize(count);
						for (int i = count - 1; i >= 0; i--) {
							list->elements[i] = ownString(pop());
						}
						stack.push_back(Value::FromExisting(list, ValueType::LIST));
					}
					DISPATCH();
				}
				OP(OP_BUILD_DICT) : {
					{
						uint8_t count = *ip++;
						auto dict = std::make_shared<DictObject>();
						std::vector<Value> ps(count); // popped last to first: insert in source order (a later duplicate key overwrites, keeping the first position)
						for (int i = count - 1; i >= 0; i--) ps[i] = pop();
						for (int i = 0; i < count; i++) {
							Value &pairVal = ps[i];
							if (pairVal.type == ValueType::PAIRED) {
								auto *pObj =
									static_cast<PairedObject *>(pairVal.ref.get());
								for (const auto &entry : pObj->pairs) {
									Value key = entry.first;
									if (key.type == ValueType::LIST || key.type == ValueType::BYTES ||
										 key.type == ValueType::SET) {
										key = deepCopy(key);
										key.isConst = true;
									}
									dictSlot(dict->items, key) = ownString(entry.second);
								}
							}
						}
						stack.push_back(Value::Dict(dict->items));
					}
					DISPATCH();
				}
				OP(OP_BUILD_SET) : {
					{
						uint8_t count = *ip++;
						auto set = std::make_shared<SetObject>();
						std::vector<Value> els(count); // popped last to first: add in source order
						for (int i = count - 1; i >= 0; i--) els[i] = pop();
						for (int i = 0; i < count; i++) {
							Value &el = els[i];
							if (el.type == ValueType::REFERENCE)
								throw OwnershipError("Cannot take a reference into a set (its elements cannot be referenced)", line, col);
							setAdd(set->elements, el);
						}
						stack.push_back(Value::Set(set->elements));
					}
					DISPATCH();
				}
				OP(OP_BUILD_TUPLE) : {
					{
						uint8_t count = *ip++;
						vector<Value> elems(count);
						for (int i = count - 1; i >= 0; i--) {
							elems[i] = pop();
							if (elems[i].type == ValueType::REFERENCE)
								throw OwnershipError("Cannot take a reference into a tuple (tuple elements cannot be referenced)", line, col);
							if (elems[i].type == ValueType::INSTANCE && elems[i].isConst)
								elems[i].frozen = true; // the tuple marks every element const; `frozen` remembers an object that was const before (a loop variable or unpacked name keeps it)
						}
						stack.push_back(Value::Tuple(elems));
					}
					DISPATCH();
				}
				OP(OP_BUILD_VECTOR) : {
					{
						uint8_t count = *ip++;
						vector<Value> elems;
						elems.resize(count);
						for (int i = count - 1; i >= 0; i--) {
							Value v = pop();
							if (!v.isNumber())
								throw TypeError("Vector elements must be numbers", line,
									col);
							elems[i] = v;
						}
						stack.push_back(Value::Vector(elems));
					}
					DISPATCH();
				}
				OP(OP_BUILD_RANGE) : {
					{
						uint8_t flags = *ip++;
						bool si = (flags & 0x01) != 0;
						bool ei = (flags & 0x02) != 0;
						Value step = pop();
						Value end = pop();
						Value start = pop();
						if (start.type == ValueType::FIXED || end.type == ValueType::FIXED || step.type == ValueType::FIXED)
							fixedRangeBounds(start, end, step); // one kind for all fixed-width bounds, then plain ints
						checkRangeBounds(start, end, step, line, col);
						bool isFloat = (start.type == ValueType::FLOAT || end.type == ValueType::FLOAT || step.type == ValueType::FLOAT);
						if (step.asFloat() == 0)
							throw ValueError("range step must not be zero", line, col);
						stack.push_back(Value::Range(start.asFloat(), end.asFloat(),
							step.asFloat(), si, ei,
							isFloat));
					}
					DISPATCH();
				}
				OP(OP_SHALLOW_COPY) : {
					shallowCopyTop(false);
					DISPATCH();
				}
				OP(OP_BIND_ALIAS) : {
					shallowCopyTop(true);
					DISPATCH();
				}
				OP(OP_JUMP_SET_OR) : {
					{
						uint16_t offset = (uint16_t)((ip[0] << 8) | ip[1]);
						ip += 2;
						if (setBarShortCircuit(stack.back(), true, line, col, globals, methodResolver, importResolver))
							ip += offset;
					}
					DISPATCH();
				}
				OP(OP_JUMP_SET_AND) : {
					{
						uint16_t offset = (uint16_t)((ip[0] << 8) | ip[1]);
						ip += 2;
						if (setBarShortCircuit(stack.back(), false, line, col, globals, methodResolver, importResolver))
							ip += offset;
					}
					DISPATCH();
				}
				OP(OP_SET_OR) : {
					{
						Value b = pop();
						Value a = pop();
						stack.push_back(setBarJoin(true, a, b, line, col, globals, methodResolver, importResolver));
					}
					DISPATCH();
				}
				OP(OP_SET_AND) : {
					{
						Value b = pop();
						Value a = pop();
						stack.push_back(setBarJoin(false, a, b, line, col, globals, methodResolver, importResolver));
					}
					DISPATCH();
				}
				OP(OP_SET_XOR) : {
					{
						Value b = pop();
						Value a = pop();
						const Value &da = a.type == ValueType::REFERENCE && a.get_ptr_safe() ? *a.get_ptr_safe() : a;
						const Value &db = b.type == ValueType::REFERENCE && b.get_ptr_safe() ? *b.get_ptr_safe() : b;
						if (da.type == ValueType::SET) {
							if (db.type != ValueType::SET)
								throw TypeError(string("a set ^ needs a set on the right, got ") + string(typeName(db.type)) + " (use `xor` for a logical test)", line, col);
							stack.push_back(EvaluateConstBinary(TokenType::BITWISE_XOR, da, db));
							DISPATCH_SCOPED();
						}
						if (invokeBinaryDunder(a, b, "__xor__", "__r_xor__", line, col)) {
							DISPATCH_SCOPED();
						}
						stack.push_back(Value::Bool(truthyOf(a, line, col, globals, methodResolver, importResolver) != truthyOf(b, line, col, globals, methodResolver, importResolver)));
					}
					DISPATCH();
				}
				OP(OP_DEEP_COPY) : {
					{
						Value v = pop();
						Value hooked;
						if (v.type == ValueType::INSTANCE && instanceCloneHook && instanceCloneHook(v, hooked)) { // runs __clone__ to completion, rejects a missing result
							stack.push_back(hooked);
						} else if (!invokeUnaryDunder(v, "__clone__", line, col)) {
							CloneDunderScope cloneScope;
							Value res = deepCopy(v);
							res.isConst = false;
							res.isLocked = false;
							res.frozen = false; // `$g` where g holds a const object: a new object, free to change
							stack.push_back(res);
						}
					}
					DISPATCH();
				}
				OP(OP_GET_INDEX) : index_value : {
					{ // list[int] in range: replace the list on the stack with the element
						Value &fb = stack[stack.size() - 2];
						const Value &fi = stack.back();
						if (fb.type == ValueType::LIST && fi.type == ValueType::INT) {
							const auto &el = static_cast<ListObject *>(fb.ref.get())->elements;
							long long k = fi.iVal < 0 ? fi.iVal + (long long)el.size() : fi.iVal;
							if (k >= 0 && k < (long long)el.size()) {
								{ // a block of its own: DISPATCH() is a computed goto, it runs no destructors
									Value e = el[k];
									if (fb.isConst)
										e.isConst = true; // an element of a const value is const
									stack.pop_back();
									stack.back() = std::move(e);
								}
								DISPATCH();
							}
						}
					}
					{
						Value index = pop();
						if (index.type == ValueType::FIXED && (index.fw & 0x0F) < 9)
							index = fixedToPlain(index); // a fixed-width int indexes like the plain int it holds
						Value base = pop();
						bool baseConst = isConstView(base);
						while (base.type == ValueType::REFERENCE) {
							if (!base.get_ptr_safe())
								throw RuntimeError("Dead-end reference", line, col);
							base = *(base.get_ptr_safe());
						}
						if (!invokeBinaryDunder(base, index, "__at__", "", line, col)) {
							stack.push_back(indexValue(base, index, line, col));
							if (baseConst)
								stack.back().isConst = true;
						}
					}
					DISPATCH();
				}
				OP(OP_SET_INDEX) : {
					{ // list[int] = value, index in range: store in place. Only when nothing the general path checks can fire:
					  // the list is not const and has no declared element type, the value is not a reference.
						const size_t n = stack.size();
						if (n >= 3) {
							Value &fb = stack[n - 3];
							const Value &fi = stack[n - 2];
							const Value &fv = stack[n - 1];
							if (fb.type == ValueType::LIST && !fb.isConst && fi.type == ValueType::INT && fv.type != ValueType::REFERENCE && fv.type != ValueType::INSTANCE) {
								auto *fl = static_cast<ListObject *>(fb.ref.get());
								long long k = fi.iVal < 0 ? fi.iVal + (long long)fl->elements.size() : fi.iVal;
								if (!fl->elemSpec && k >= 0 && k < (long long)fl->elements.size()) {
									ownStored(stack[n - 1]);
									fl->elements[k] = fv;
									stack[n - 3] = std::move(stack[n - 1]); // the stored value is the result
									stack.resize(n - 2);
									DISPATCH();
								}
							}
						}
					}
					{
						Value val = pop();
						Value index = pop();
						if (index.type == ValueType::FIXED && (index.fw & 0x0F) < 9)
							index = fixedToPlain(index);
						Value base = pop();
						if (isConstView(base))
							throw ConstError("Cannot modify a const value", line, col);
						if (val.type == ValueType::INSTANCE && base.type != ValueType::INSTANCE)
							bindCopyHook(val, line, col); // an element store runs __copy__ (ruling 3)
						if (base.type != ValueType::INSTANCE) ownStored(val);
						bool dunderFound = false;
						if (base.type == ValueType::INSTANCE) {
							auto *inst = static_cast<InstanceObject *>(base.ref.get());
							ClassObject *cls = inst->klass;
							ClassObject::MethodInfo *putMethod = nullptr;
							for (auto *ancestor : cls->mro) {
								if (ancestor->methods.count("__put__")) {
									putMethod = &ancestor->methods["__put__"];
									break;
								}
							}
							if (putMethod) {
								dunderFound = true;
								Value classObjVal;
								classObjVal.type = ValueType::CLASS;
								classObjVal.ref = std::shared_ptr<HeapObject>(cls, [](HeapObject *) {});
								if (putMethod->func.type == ValueType::NATIVE_FUNCTION) {
									auto *nat = static_cast<NativeFunctionObject *>(putMethod->func.ref.get());
									std::vector<Value> args = {base, classObjVal, index, val};
									nat->func(args, line, col);
								} else {
									const Value args[] = {base, classObjVal, index, val};
									callNested(globals, methodResolver, importResolver, putMethod->func, args, 4, line, col);
								}
								stack.push_back(val);
							}
						}
						if (!dunderFound) {
							if (base.type == ValueType::LIST) {
								auto *list = static_cast<ListObject *>(base.ref.get());
								if (index.type == ValueType::RANGE) { // like the read: xs[a..b] is xs[a:b] (an inclusive end gets + 1)
									auto *r = static_cast<RangeObject *>(index.ref.get());
									if (r->isFloat || (r->isValid && r->step <= 0))
										throw IndexError("A range used as an index must be a non-empty integer range with a positive step", line, col);
									// ruling 10: the bounds are slice bounds, a negative one counts from the back at either end (`a[0..-1] = v` is `a[0:-1] = v`);
									// a range that runs backwards (start past end) replaces nothing and inserts at its start
									long long lo = (long long)r->start + (r->startInclusive ? 0 : (long long)r->step);
									Value hiV = Value::Int((long long)r->end + (r->endInclusive ? 1 : 0));
									if (r->endInclusive && r->end == -1)
										hiV = Value::None(); // `a[1...-1] = v` replaces through the last element
									index = Value::Slice(Value::Int(lo), hiV, Value::Int((long long)(r->step > 0 ? r->step : 1)));
								}
								if (index.type == ValueType::SLICE) {
									// xs[a:b] = values replaces that part (steps other than 1 are not supported)
									auto *sl = static_cast<SliceObject *>(index.ref.get());
									if (sl->step.type == ValueType::INT && sl->step.asInt() != 1)
										throw ValueError("Slice assignment does not support a step", line, col);
									std::vector<Value> repl;
									if (val.type == ValueType::LIST)
										repl = static_cast<ListObject *>(val.ref.get())->elements;
									else if (val.type == ValueType::TUPLE)
										repl = static_cast<TupleObject *>(val.ref.get())->elements;
									else
										throw TypeError("Slice assignment needs a list or tuple", line, col);
									long long len = (long long)list->elements.size();
									long long a = sl->start.type == ValueType::INT ? sl->start.asInt() : 0;
									long long b = sl->end.type == ValueType::INT ? sl->end.asInt() : len;
									if (a < 0)
										a += len;
									if (b < 0)
										b += len;
									a = std::max(0LL, std::min(a, len));
									b = std::max(a, std::min(b, len));
									for (const auto &r : repl)
										checkElementWrite(base, r, line, col); // typed list: reject before anything changes
									std::vector<Value> gone(std::make_move_iterator(list->elements.begin() + a), std::make_move_iterator(list->elements.begin() + b));
									list->elements.erase(list->elements.begin() + a, list->elements.begin() + b);
									list->elements.insert(list->elements.begin() + a, repl.begin(), repl.end());
									stack.push_back(val);
									for (auto &g : gone) g = Value(); // the list is whole again when a destructor runs; front to back on every platform (libc++'s vector destroys back to front)
									DISPATCH_SCOPED();
								}
								if (!index.isNumber() || index.type == ValueType::FLOAT || index.type == ValueType::BOOL)
									throw TypeError("List index must be a number", line,
										col);
								long long idx = index.asInt();
								if (idx < 0)
									idx += list->elements.size();
								if (idx < 0 || idx >= (long long)list->elements.size())
									throw IndexError("List assignment index out of range",
										line, col);
								checkElementWrite(base, val, line, col);
								checkRefLoop(val, &list->elements[idx], line, col);
								list->elements[idx] = val;
							} else if (base.type == ValueType::BYTES) {
								auto &d = bytesOf(base);
								if (index.type == ValueType::RANGE) { // xs[a..b] = v is xs[a:b] = v, as for a list
									auto *r = static_cast<RangeObject *>(index.ref.get());
									if (r->isFloat || (r->isValid && r->step <= 0))
										throw IndexError("A range used as an index must be a non-empty integer range with a positive step", line, col);
									long long lo = (long long)r->start + (r->startInclusive ? 0 : (long long)r->step);
									Value hiV = Value::Int((long long)r->end + (r->endInclusive ? 1 : 0));
									if (r->endInclusive && r->end == -1)
										hiV = Value::None();
									index = Value::Slice(Value::Int(lo), hiV, Value::Int((long long)(r->step > 0 ? r->step : 1)));
								}
								if (index.type == ValueType::SLICE) { // xs[a:b] = bytes / list of ints (steps other than 1 are not supported)
									auto *sl = static_cast<SliceObject *>(index.ref.get());
									if (sl->step.type == ValueType::INT && sl->step.asInt() != 1)
										throw ValueError("Slice assignment does not support a step", line, col);
									if (val.type != ValueType::BYTES && val.type != ValueType::LIST && val.type != ValueType::TUPLE)
										throw TypeError("Slice assignment needs a bytes, list or tuple", line, col);
									std::vector<uint8_t> repl;
									try {
										repl = bytesFromIterable(val);
									} catch (LangError &e) {
										if (e.line == 0)
											e.line = line, e.col = col;
										throw;
									}
									long long len = (long long)d.size();
									long long a = sl->start.type == ValueType::INT ? sl->start.asInt() : 0;
									long long b = sl->end.type == ValueType::INT ? sl->end.asInt() : len;
									if (a < 0)
										a += len;
									if (b < 0)
										b += len;
									a = std::max(0LL, std::min(a, len));
									b = std::max(a, std::min(b, len));
									d.erase(d.begin() + a, d.begin() + b);
									d.insert(d.begin() + a, repl.begin(), repl.end());
								} else {
									if (!index.isNumber() || index.type == ValueType::FLOAT || index.type == ValueType::BOOL)
										throw TypeError("Bytes index must be a number", line, col);
									long long idx = index.asInt();
									if (idx < 0)
										idx += d.size();
									if (idx < 0 || idx >= (long long)d.size())
										throw IndexError("Bytes assignment index out of range", line, col);
									try {
										d[idx] = bytesElemOf(val);
									} catch (LangError &e) {
										if (e.line == 0)
											e.line = line, e.col = col;
										throw;
									}
								}
							} else if (base.type == ValueType::DICT) {
								auto *dict = static_cast<DictObject *>(base.ref.get());
								if (index.type == ValueType::SLICE)
									throw TypeError("A dictionary has no slices: index it with one key", line, col);
								if (index.type == ValueType::LIST || index.type == ValueType::BYTES ||
									 index.type == ValueType::SET) {
									index = deepCopy(index);
									index.isConst = true;
								}
								checkDictWrite(base, index, val, line, col);
								if (auto it = dict->items.find(index); it != dict->items.end())
									checkRefLoop(val, &it->second, line, col);
								dictSlot(dict->items, index) = val;
							} else if (base.type == ValueType::STRING) {
								auto *str = static_cast<StringObject *>(base.ref.get());
								if (!index.isNumber() || index.type == ValueType::FLOAT || index.type == ValueType::BOOL)
									throw TypeError("String index must be a number", line,
										col);
								long long idx = index.asInt();
								if (idx < 0)
									idx += str->value.size();
								if (idx < 0 || idx >= (long long)str->value.size())
									throw IndexError("String assignment index out of range",
										line, col);
								if (val.type != ValueType::STRING)
									throw TypeError("String item assignment needs a string, got " + std::string(typeName(val.type)) + "()", line, col);
								if (val.asString().size() != 1)
									throw ValueError("String element assignment needs a one-character string (strings keep their length)", line, col);
								str->value[idx] = val.asString()[0];
							} else if (base.type == ValueType::VECTOR) {
								auto *vec = static_cast<VectorObject *>(base.ref.get());
								if (!index.isNumber() || index.type == ValueType::FLOAT || index.type == ValueType::BOOL)
									throw TypeError("Vector index must be a number", line,
										col);
								long long idx = index.asInt();
								if (idx < 0)
									idx += vec->elements.size();
								if (idx < 0 || idx >= (long long)vec->elements.size())
									throw IndexError("Vector assignment index out of range",
										line, col);
								if (!val.isNumber())
									throw TypeError("Vector items must be numbers, got " + std::string(typeName(val.type)) + "()", line, col);
								checkElementWrite(base, val, line, col);
								if (val.type == ValueType::BIGINT)
									throw OverflowError("an int element of a vector must fit 64 bits", line, col);
								vec->elements[idx] = val;
							} else if (base.type == ValueType::SET) {
								throw TypeError("A set has no positions: it does not support indexing or slicing", line, col);
							} else if (base.type == ValueType::TUPLE)
								throw MutationError("Tuple object does not support item assignment", line, col);
							else
								throw MutationError("Object does not support item assignment", line, col);
							stack.push_back(val);
						}
					}
					DISPATCH();
				}
				OP(OP_INC_INDEX) : {
					{
						uint8_t isInc = *ip++;
						uint8_t isPrefix = *ip++;
						Value index = pop();
						if (index.type == ValueType::FIXED && (index.fw & 0x0F) < 9)
							index = fixedToPlain(index);
						Value obj = pop();
						if (isConstView(obj))
							throw ConstError("Cannot modify a const value", line, col);

						if (obj.type == ValueType::REFERENCE) {
							if (obj.get_ptr_safe() == nullptr)
								throw RuntimeError("Null pointer dereference.", line, col);
							obj = *(obj.get_ptr_safe());
						}
						if (index.type == ValueType::FIXED && !fwIsFloat(fwKind(index)) && obj.type != ValueType::DICT && obj.type != ValueType::INSTANCE)
							index = fixedToPlain(index);
						auto elementHook = [&](const char *hook, const std::vector<Value> &args) -> Value { // `o[i]++` of an object: __at__, then __put__
							for (auto *c : static_cast<InstanceObject *>(obj.ref.get())->klass->mro)
								if (auto it = c->methods.find(hook); it != c->methods.end())
									return callMethodNested(globals, methodResolver, importResolver, obj, c, it->second.func, args, line, col);
							if (string_view(hook) == "__put__")
								throw MutationError("Object does not support item assignment", line, col); // as `o[i] += 1`
							throw TypeError("Cannot increment index on this object type", line, col).help(string("define ") + hook + " in the class");
						};

						Value oldVal;
						if (obj.type == ValueType::DICT) {
							auto *dictObj = static_cast<DictObject *>(obj.ref.get());
							if (dictObj->items.find(index) != dictObj->items.end()) {
								oldVal = dictObj->items[index];
							} else {
								throw KeyError("Key not found in dict", line, col);
							}
						} else if (obj.type == ValueType::LIST) {
							auto *listObj = static_cast<ListObject *>(obj.ref.get());
							if (index.type != ValueType::INT)
								throw TypeError("List indices must be integers", line, col);
							long long i = index.iVal;
							if (i < 0)
								i += listObj->elements.size();
							if (i < 0 || i >= (long long)listObj->elements.size())
								throw IndexError("List index out of bounds", line, col);
							oldVal = listObj->elements[i];
						} else if (obj.type == ValueType::VECTOR || obj.type == ValueType::BYTES) {
							oldVal = indexValue(obj, index, line, col);
						} else if (obj.type == ValueType::INSTANCE) {
							oldVal = elementHook("__at__", {index});
						} else {
							throw TypeError("Cannot increment index on this object type", line, col);
						}

						Value newVal;
						if (oldVal.type == ValueType::INT) {
							{ long long r; newVal = __builtin_add_overflow(oldVal.iVal, isInc ? 1LL : -1LL, &r) ? BigIntObject::add(Value::BigInt(oldVal.iVal), Value::BigInt(isInc ? 1 : -1)) : Value::Int(r); }
						} else if (oldVal.type == ValueType::BIGINT) {
							newVal = BigIntObject::add(oldVal, Value::BigInt(isInc ? 1 : -1));
						} else if (oldVal.type == ValueType::FLOAT) {
							newVal = Value::Float(oldVal.fVal + (isInc ? 1.0 : -1.0));
						} else if (oldVal.type == ValueType::INSTANCE || oldVal.type == ValueType::FIXED) { // an object: its __increment__ / __decrement__ (or the += / + fallbacks)
							Value cur = oldVal;
							if (!isPrefix && cur.type == ValueType::INSTANCE)
								oldVal = deepCopy(cur); // the postfix result is the value before an in-place dunder
							incDecValue(cur, isInc, line, col);
							newVal = pop();
						} else {
							throw TypeError("Increment/Decrement requires numeric property", line, col);
						}

						if (newVal.type != oldVal.type || newVal.type == ValueType::FIXED)
							checkElementWrite(obj, newVal, line, col); // an int that grows into a BigInt must still fit list[int]
						if (obj.type == ValueType::DICT) {
							auto *dictObj = static_cast<DictObject *>(obj.ref.get());
							if (newVal.type != oldVal.type || newVal.type == ValueType::FIXED)
								checkDictWrite(obj, index, newVal, line, col);
							dictObj->items[index] = newVal;
						} else if (obj.type == ValueType::VECTOR) {
							if (newVal.type == ValueType::BIGINT)
								throw OverflowError("an int element of a vector must fit 64 bits", line, col);
							auto &el = static_cast<VectorObject *>(obj.ref.get())->elements;
							el[index.asInt() < 0 ? index.asInt() + (long long)el.size() : index.asInt()] = newVal;
						} else if (obj.type == ValueType::BYTES) {
							auto &d = bytesOf(obj);
							d[index.asInt() < 0 ? index.asInt() + (long long)d.size() : index.asInt()] = (uint8_t)newVal.iVal; // a uint8 + 1 that does not fit has raised already
						} else if (obj.type == ValueType::INSTANCE) {
							elementHook("__put__", {index, newVal});
						} else if (obj.type == ValueType::LIST) {
							auto *listObj = static_cast<ListObject *>(obj.ref.get());
							long long i = index.iVal;
							if (i < 0)
								i += listObj->elements.size();
							listObj->elements[i] = newVal;
						}

						stack.push_back(isPrefix ? newVal : oldVal);
					}
					DISPATCH();
				}
				OP(OP_INVOKE) : {
					{
						size_t nameIdx = wideName(ip);
						uint8_t argCount = *ip++;
						const string &methodName = currentChunk->constants[nameIdx].asString();
						Value receiver = stack[stack.size() - 1 - argCount];
						bool shouldDispatch = false;

						if (receiver.type == ValueType::DICT && static_cast<DictObject *>(receiver.ref.get())->isModule) {
							auto &members = static_cast<DictObject *>(receiver.ref.get())->items;
							auto member = members.find(currentChunk->constants[nameIdx]); // the name constant is already a string Value
							if (member != members.end()) {
								Value callee = member->second;
								stack.erase(stack.end() - 1 - argCount);
								callSynced(callee, argCount, line, col);
								shouldDispatch = true;
							} else
								checkPrivateModuleMember(receiver, methodName, line, col);
						}

						if (receiver.type == ValueType::INSTANCE ||
							 receiver.type == ValueType::CLASS ||
							 receiver.type == ValueType::SUPER) {

							Value methodToCall;
							Value selfVal = Value::None();
							Value objVal = Value::None();
							ClassObject *startClass = nullptr;

							if (receiver.type == ValueType::SUPER) {
								auto *superObj = static_cast<SuperObject *>(receiver.ref.get());
								startClass = superObj->startClass;
								selfVal = superObj->instance;
							} else if (receiver.type == ValueType::INSTANCE) {
								auto *instance = static_cast<InstanceObject *>(receiver.ref.get());
								startClass = instance->klass;
								selfVal = receiver;
							} else {
								startClass = static_cast<ClassObject *>(receiver.ref.get());
								selfVal = Value::None();
							}

							ClassObject *methodOwner = nullptr;
							ClassObject::MethodInfo *methodInfo = nullptr;

							if (receiver.type == ValueType::INSTANCE) {
								auto *inst = static_cast<InstanceObject *>(receiver.ref.get());
								auto dynIt = inst->fields.empty() ? inst->fields.end() : inst->fields.find(methodName);
								if (dynIt != inst->fields.end()) {
									Value dynamicMethod = dynIt->second;
									{
										Value shown = dynamicMethod.type == ValueType::REFERENCE && dynamicMethod.get_ptr_safe() ? *dynamicMethod.get_ptr_safe() : dynamicMethod;
										switch (shown.type) {
										case ValueType::FUNCTION: case ValueType::NATIVE_FUNCTION: case ValueType::OVERLOAD: case ValueType::CLASS: case ValueType::INSTANCE: case ValueType::SUPER:
											break;
										default:
											throw TypeError("'" + methodName + "' is a field of " + inst->klass->name + " holding " + typeSpecName(shown.type) + ", not a callable", line, col)
												.help("a field and a method share one name space; fields are read without ()");
										}
									}
									vector<Value> args(argCount);
									for (int i = argCount - 1; i >= 0; i--)
										args[i] = pop();
									pop();
									for (const auto &v : args)
										stack.push_back(v);
									callSynced(dynamicMethod, argCount, line, col);
									shouldDispatch = true;
								}
							}

							auto &slot = attrCacheOf(nameIdx).invoke;
							ClassObject *callerCls = frame->function ? frame->function->owner : nullptr;
							bool siteHit = false;
							if (!shouldDispatch) {
								if (slot.cls == startClass && slot.epoch == g_classEpoch && slot.caller == callerCls) {
									methodOwner = slot.owner; // found and access-checked in this state of the classes
									methodInfo = slot.method; // null: a static field of methodOwner holds the callable
									siteHit = true;
								} else {
									for (auto *ancestor : startClass->mro) {
										auto mit = ancestor->methods.find(methodName);
										if (mit != ancestor->methods.end()) {
											methodOwner = ancestor;
											methodInfo = &mit->second;
											break;
										}
									}
								}

								if (!methodInfo) {
									bool foundStatic = false;
									for (auto *ancestor : startClass->mro) {
										if (siteHit ? ancestor == methodOwner : ancestor->staticFields.count(methodName) != 0) {
											auto sfIt = ancestor->staticFields.find(methodName);
											if (sfIt == ancestor->staticFields.end())
												continue;
											if (!siteHit) {
												slot.cls = startClass;
												slot.caller = callerCls;
												slot.epoch = g_classEpoch;
												slot.owner = ancestor;
												slot.method = nullptr;
											}
											Value staticCallable = sfIt->second;
											stack.erase(stack.end() - 1 - argCount);
											callSynced(staticCallable, argCount, line, col);
											foundStatic = true;
											shouldDispatch = true;
											break;
										}
									}
									if (!foundStatic && receiver.type == ValueType::SUPER && methodName == "__construct__" && argCount == 0) {
										pop(); // no constructor anywhere above: `super().__construct__()` has nothing to run
										stack.push_back(Value::None());
										foundStatic = shouldDispatch = true;
									}
									if (!foundStatic)
										throw noAttribute("'" + startClass->name + "' object", methodName, startClass, receiver.type == ValueType::INSTANCE ? static_cast<InstanceObject *>(receiver.ref.get()) : nullptr, line, col);
								}

								if (!shouldDispatch) {
									if (!siteHit && methodInfo->access != AccessLevel::PUBLIC && !memberAllowed(methodInfo->access, methodOwner, &methodName)) {
										bool priv = methodInfo->access == AccessLevel::PRIVATE;
										throw AccessError("Cannot access " + string(priv ? "private" : "protected") + " method '" + methodName + "' of '" + methodOwner->name + "'", line, col)
											.help(priv ? "a private method can only be called by methods of '" + methodOwner->name + "'"
														  : "a protected method can only be called by '" + methodOwner->name + "' and its subclasses");
									}

									if (!siteHit) {
										slot.cls = startClass;
										slot.caller = callerCls;
										slot.epoch = g_classEpoch;
										slot.owner = methodOwner;
										slot.method = methodInfo;
									}
									methodToCall = methodInfo->func;
									objVal.type = ValueType::CLASS;
									// a native method sees the class it was called on (Color.names() lists Color, not Enum)
									// obj: the class the call was made on (the instance's real class for super())
									ClassObject *objClass = receiver.type == ValueType::SUPER ? static_cast<SuperObject *>(receiver.ref.get())->objClass : startClass;
									objVal.ref = borrowRef(objClass);

									if (receiver.type == ValueType::CLASS && methodToCall.type == ValueType::FUNCTION && static_cast<FunctionObject *>(methodToCall.ref.get())->usesSelf)
										throw AttributeError("Instance method '" + methodName + "' of class '" + startClass->name + "' called on the class (no instance)", line, col)
											.help("call it on an object: `Cls().method()`");
									// [receiver, args...] becomes [self, obj, args...] in place
									stack[stack.size() - 1 - argCount] = selfVal;
									stack.insert(stack.end() - argCount, objVal);

									callSynced(methodToCall, argCount + 2, line, col);
									shouldDispatch = true;
								}
							}
						}

						// `xs.append(v)` on a list that is not const: exactly what Resolve_methods does for it (element type check,
						// push, the list is the result), without the mock AST node. Anything else (const list, string, reference)
						// takes the general path below, so its errors and messages are unchanged.
						if (!shouldDispatch && argCount == 1 && receiver.type == ValueType::LIST && !receiver.isConst && methodName == "append") {
							if (stack.back().type == ValueType::INSTANCE) { // append stores a bound copy: __copy__ runs (ruling 3, 2026-12-14)
								Value av = pop();
								bindCopyHook(av, line, col);
								stack.push_back(std::move(av));
							}
							checkElementWrite(receiver, stack.back(), line, col);
							ownStored(stack.back());
							static_cast<ListObject *>(receiver.ref.get())->elements.push_back(stack.back());
							stack.pop_back(); // the receiver stays on the stack: append() gives the list back
							shouldDispatch = true;
						}

						if (!shouldDispatch) {
							// Fallback: Dummy AST execution
							vector<ValueExpr *> dummyArgs(argCount);
							for (int i = argCount - 1; i >= 0; i--)
								dummyArgs[i] = new ValueExpr(pop());
							Value targetVal = pop();
							if (argCount > 0 && hasPctArg(dummyArgs)) {
								try {
									bindNamedMethodArgs(targetVal, methodName, dummyArgs, line, col);
								} catch (...) {
									for (auto *a : dummyArgs) delete a;
									throw;
								}
							}
							ValueExpr *dummyObject = new ValueExpr(targetVal);

							vector<Expr *> exprArgs(dummyArgs.begin(), dummyArgs.end());
							MethodCallExpr mockAST(dummyObject, methodName, exprArgs);
							mockAST.line = line;
							mockAST.col = col;

							if (!methodResolver) {
								delete dummyObject;
								for (auto *a : dummyArgs)
									delete a;
								throw EnvironmentError("VM methodResolver bridge not initialized.", line, col);
							}

							Value result;
							try {
								result = methodResolver(&mockAST);
							} catch (...) {
								delete dummyObject;
								for (auto *a : dummyArgs)
									delete a;
								throw;
							}

							delete dummyObject;
							for (auto *a : dummyArgs)
								delete a;

							stack.push_back(result);
						}
					}
					DISPATCH();
				}
				OP(OP_TRY_ENTER) : {
					{
						if (isCTLE)
							throw CTLEAbort(); // ruling 12: a try (its finally may return and swallow an abort, losing the output of the try part) is never folded
						uint8_t cHi = *ip++;
						uint8_t cLo = *ip++;
						uint8_t fHi = *ip++;
						uint8_t fLo = *ip++;
						int catchOffset = (cHi << 8) | cLo;
						int finallyOffset = (fHi << 8) | fLo;
						ExceptionHandler h;
						h.chunk = currentChunk;
						h.stackDepth = (int)stack.size();
						int currentOffset = (int)(ip - 4 - currentChunk->code.data());
						h.catchAddress = currentOffset + catchOffset;
						h.finallyAddress =
							(finallyOffset == 0) ? -1 : currentOffset + finallyOffset;
						h.shielded = g_hot.shielded;
						frame->handlerStack.push_back(h);
					}
					DISPATCH();
				}

				OP(OP_TRY_EXIT) : {
					{
						if (g_hot.pendingWarning)
							raisePendingWarning(); // a destructor failed inside this try: its catch is still active
						if (!frame->handlerStack.empty()) {
							g_hot.shieldBefore = frame->handlerStack.back().shielded;
							frame->handlerStack.pop_back();
						}
					}
					DISPATCH();
				}
				OP(OP_SHIELD_BEGIN) : {
					{
						stack.push_back(Value::Bool(g_hot.shieldBefore));
						concShield(true);
					}
					DISPATCH();
				}
				OP(OP_SHIELD_END) : {
					{
						if (!stack[frame->basePointer + *ip++].bVal)
							concShield(false);
					}
					DISPATCH();
				}
				OP(OP_THROW) : {
					{
						Value typeVal = pop();
						Value thrown = pop();
						// `throw ValueError, "msg"` names a built-in type; `throw expr` (type "") throws an error instance
						if (typeVal.asString().empty()) {
#ifdef USE_COMPUTED_GOTOS
							if (isThrowableValue(thrown)) { // `throw err`: also straight to the handler
								LangError err = thrownAgain(thrown, false);
								handleLangError(err, false);
								currentChunk = frame->function ? frame->function->chunk : &chunk;
								goto dispatch_scoped;
							}
#else
							if (isThrowableValue(thrown)) throw thrownAgain(thrown, false);
#endif
							throwErrorValue(thrown, line, col);
						}
#ifdef USE_COMPUTED_GOTOS
						{ // PROTOTYPE: find the handler directly; a C++ throw costs about 2 microseconds of unwinding
							LangError err = makeError(typeVal.asString(), thrown.type == ValueType::STRING ? thrown.asString() : valueToString(thrown), line, col);
							handleLangError(err, false);
						}
						currentChunk = frame->function ? frame->function->chunk : &chunk;
						goto dispatch_scoped;
#else
						throw makeError(typeVal.asString(), thrown.type == ValueType::STRING ? thrown.asString() : valueToString(thrown), line, col);
#endif
					}
					DISPATCH();
				}
				OP(OP_CATCH) : {
					{
						uint8_t count = *ip++;
						const size_t hi = wideHi; // one prefix for all the names of the clause
						wideHi = 0;
						const Value &errorVal = stack.back();
						bool match = false;
						for (int i = 0; i < count; i++) {
							const size_t typeIdx = hi | *ip++;
							match = match || errorValueMatches(errorVal, currentChunk->constants[typeIdx].asString());
						}
						stack.push_back(Value::Bool(match));
					}
					DISPATCH();
				}
				OP(OP_RETHROW) : {
					{
						Value errorVal = pop();
#ifdef USE_COMPUTED_GOTOS
						if (isThrowableValue(errorVal)) {
							LangError err = thrownAgain(errorVal, true);
							handleLangError(err, false);
							currentChunk = frame->function ? frame->function->chunk : &chunk;
							goto dispatch_scoped;
						}
#else
						if (isThrowableValue(errorVal)) throw thrownAgain(errorVal, true);
#endif
						throwErrorValue(errorVal, line, col, true);
					}
					DISPATCH();
				}
				OP(OP_END_FINALLY) : {
					bool goToReturn = false;
					{
						if (isHandlingError) {
							isHandlingError = false;
							Value err = pendingError;
							pendingError = Value::NoType();
#ifdef USE_COMPUTED_GOTOS
							if (isThrowableValue(err)) {
								LangError le = thrownAgain(err, true);
								handleLangError(le, false);
								currentChunk = frame->function ? frame->function->chunk : &chunk;
								goto dispatch_scoped;
							}
#else
							if (isThrowableValue(err)) throw thrownAgain(err, true);
#endif
							throwErrorValue(err, line, col, true);
						}
						if (isReturning) {
							isReturning = false;
							stack.push_back(pendingReturn);
							goToReturn = true;
						}
					}
					if (goToReturn) {
						goto execute_return;
					}
					DISPATCH();
				}
				OP(OP_CHECK_TYPE) : {
					{
						uint8_t specIdx = *ip++;
						size_t nameIdx = wideName(ip);
						{ // a scalar that already has the declared type: nothing to check, widen or attach (and no message to build)
							const TypeSpec &ts = *currentChunk->typeSpecs[specIdx];
							ValueType vt = stack.back().type;
							if (vt == ts.base && (vt == ValueType::INT || vt == ValueType::FLOAT || vt == ValueType::BOOL || vt == ValueType::STRING) && ts.isPlain() && !ts.isRef)
								DISPATCH();
						}
						const Value &what = currentChunk->constants[nameIdx];
						if (what.asString()[0] == '@') // after REF_LOCAL / REF_VAR: the reference keeps the variable's declared type
							declareRef(stack.back(), currentChunk->typeSpecs[specIdx], what);
						else
							enforceType(stack.back(), currentChunk->typeSpecs[specIdx], "'" + what.asString() + "'", line, col);
					}
					DISPATCH();
				}
				OP(OP_ARITH_LOCAL) : {
					{ // `x += e` (kind 0), `-=` (1), `*=` (2) straight into a local of fixed numeric type
						uint8_t slot = *ip++;
						uint8_t kind = *ip++;
						Value *t = &stack[frame->basePointer + slot];
						if (isCTLE && t->type == ValueType::NOTYPE)
							throw CTLEAbort(); // compile-time loop folding: the variable's value is not known
						if (t->type == ValueType::REFERENCE) {
							if (t->isConst)
								throw ConstError("Cannot assign to const reference", line, col);
							t = t->get_ptr_safe();
						}
						if (t->isConst)
							throw ConstError("Cannot assign to const variable", line, col);
						const Value &r = stack.back();
						long long res;
						if (t->type == ValueType::INT && r.type == ValueType::INT &&
							 !(kind == 0 ? __builtin_add_overflow(t->iVal, r.iVal, &res) : kind == 1 ? __builtin_sub_overflow(t->iVal, r.iVal, &res) : __builtin_mul_overflow(t->iVal, r.iVal, &res))) {
							t->iVal = res;
						} else if (t->type == ValueType::FLOAT && (r.type == ValueType::FLOAT || r.type == ValueType::INT)) {
							double d = r.type == ValueType::FLOAT ? r.fVal : (double)r.iVal;
							t->fVal = kind == 0 ? t->fVal + d : kind == 1 ? t->fVal - d : t->fVal * d;
						} else if (fixedFast(kind == 0 ? '+' : kind == 1 ? '-' : '*', *t, r)) {
						} else { // overflow into BigInt, mixed types: same result as `x = x op e`, then the lock check
							Value v;
							try {
								v = EvaluateConstBinaryAt(line, col, kind == 0 ? TokenType::PLUS : kind == 1 ? TokenType::MINUS : TokenType::STAR, *t, r);
							} catch (const std::runtime_error &e) {
								throwOpError(e, line, col);
							}
							if (t->isLocked && lockForbids(stack[frame->basePointer + slot], *t, v))
								throw TypeError(v.type == ValueType::BIGINT ? string("Cannot change type of locked variable (an int() stays an int(); no growing into a BigInt)") : "Cannot change type of locked variable: it holds " + typeSpecName(t->type) + ", got " + typeSpecName(v.type), line, col);
							if (v.type != t->type)
								checkRefWrite(stack[frame->basePointer + slot], v, line, col);
							v.isConst = t->isConst; // flags first: the store may run a __destruct__ that frees the slot (an element of a list it empties)
							v.isLocked = t->isLocked;
							*t = v;
						}
						stackLife->kill(stack.size() - 1);
						stack.pop_back();
					}
					DISPATCH();
				}
				OP(OP_SPREAD_ARG) : {
					{
						uint8_t kind = *ip++;
						Value v = pop();
						Value &listVal = stack.back();
						if (listVal.type != ValueType::LIST)
							throw InternalError("SPREAD_ARG without an argument list", line, col);
						auto *list = static_cast<ListObject *>(listVal.ref.get());
						if (kind == 0) {
							list->elements.push_back(v);
						} else if (kind == 1) {
							const Value *src = &v;
							if (v.type == ValueType::REFERENCE && v.get_ptr_safe())
								src = v.get_ptr_safe();
							if (src->type == ValueType::LIST)
								for (auto &x : static_cast<ListObject *>(src->ref.get())->elements)
									list->elements.push_back(x);
							else if (src->type == ValueType::TUPLE)
								for (auto &x : static_cast<TupleObject *>(src->ref.get())->elements)
									list->elements.push_back(x);
							else if (src->type == ValueType::VECTOR)
								for (auto &x : static_cast<VectorObject *>(src->ref.get())->elements)
									list->elements.push_back(x);
							else if (src->type == ValueType::SET)
								for (auto &x : static_cast<SetObject *>(src->ref.get())->elements)
									list->elements.push_back(x);
							else
								throw TypeError("Cannot unpack a " + string(typeName(src->type)) + "() with '*' in a call", line, col)
									.help("'*' takes a list, tuple, set or vector; to pass keyword arguments from a dict write '**d'");
						} else {
							const Value *src = &v;
							if (v.type == ValueType::REFERENCE && v.get_ptr_safe())
								src = v.get_ptr_safe();
							if (src->type != ValueType::DICT)
								throw TypeError("Cannot unpack a " + string(typeName(src->type)) + "() with '**' in a call", line, col)
									.help("'**' takes a dict whose keys are strings");
							for (auto &kv : static_cast<DictObject *>(src->ref.get())->items) {
								if (kv.first.type != ValueType::STRING)
									throw TypeError("'**' needs a dict with string keys (got a " + string(typeName(kv.first.type)) + "() key)", line, col);
								list->elements.push_back(Value::Paired({{kv.first, kv.second}}));
							}
						}
					}
					DISPATCH();
				}
				OP(OP_SPREAD_EXPAND) : {
					{
						uint8_t kind = *ip++; // the CALL (argument count at ip[1]) or INVOKE (ip[2]) follows
						Value callee;
						if (kind == 0)
							callee = pop();
						Value listVal = pop();
						if (listVal.type != ValueType::LIST)
							throw InternalError("SPREAD_EXPAND without an argument list", line, col);
						auto *list = static_cast<ListObject *>(listVal.ref.get());
						if (list->elements.size() > 255)
							throw TooManyArgumentsError("Too many arguments in a call with '*' / '**' (" + std::to_string(list->elements.size()) + "; the limit is 255)", line, col);
						for (auto &x : list->elements)
							stack.push_back(x);
						if (kind == 0)
							stack.push_back(callee);
						// self-patching: this instruction and the call sit side by side, nothing runs between them
						const_cast<uint8_t *>(ip)[kind == 0 ? 1 : 2] = (uint8_t)list->elements.size();
					}
					DISPATCH();
				}
				OP(OP_UNPACK_N) : {
					{
						size_t n = *ip++;
						const bool makeConst = n & 0x80; // `let const a, b = pair` in a function: the new locals are const
						n &= 0x7f;
						Value v = pop();
						bool whole = isConstView(v);
						while (v.type == ValueType::REFERENCE && v.get_ptr_safe())
							v = *(v.get_ptr_safe());
						whole = (whole || v.isConst || v.frozen) && v.type != ValueType::TUPLE; // a tuple is const as a rule: only an element that was const before counts
						std::vector<Value> *elems = v.type == ValueType::LIST	 ? &static_cast<ListObject *>(v.ref.get())->elements
																: v.type == ValueType::TUPLE ? &static_cast<TupleObject *>(v.ref.get())->elements
																									  : nullptr;
						if (!elems)
							throw TypeError("Cannot unpack " + std::string(typeName(v.type)) + " into " + std::to_string(n) + " variables: expected a tuple or list", line, col);
						if (elems->size() != n)
							throw ValueError("Cannot unpack " + std::to_string(elems->size()) + " values into " + std::to_string(n) + " variables", line, col);
						std::vector<Value> copy = v.ref.use_count() == 1 ? std::move(*elems) : *elems; // (nothing else holds `v`: its elements move out)
						const bool tuple = v.type == ValueType::TUPLE;
						v = Value();
						for (auto &e : copy) {
							const bool keepConst = constInstance(e, whole, tuple);
							e.isConst = false; // a tuple's elements are const; the new variables are not
							if (keepConst)
								e.frozen = true; // ... but an object in them stays const
							if (e.type == ValueType::INSTANCE)
								bindCopyHook(e, line, col);
							else if (e.ref && e.ref.use_count() > 1 && e.type != ValueType::CLASS && e.type != ValueType::REFERENCE) // `let a, b = xs` copies like `let a = xs[0]` (30 Dec 2026)
								e = shallowCopy(e);
							e.isConst = e.isLocked = false;
							e.isConst = makeConst;
							stack.push_back(std::move(e));
						}
					}
					DISPATCH();
				}
				OP(OP_INCDEC) : {
					{
						uint8_t flags = *ip++; // bit 0: increment, bit 1: postfix (stack: [old, value])
						bool inc = flags & 1;
						Value &t = stack.back();
						if (t.type == ValueType::INT && t.iVal != (inc ? LLONG_MAX : LLONG_MIN)) {
							t = Value::Int(t.iVal + (inc ? 1 : -1));
						} else if (t.type == ValueType::FLOAT) {
							t = Value::Float(t.fVal + (inc ? 1.0 : -1.0));
						} else {
							Value v = pop();
							if ((flags & 2) && v.type == ValueType::INSTANCE)
								stack.back() = deepCopy(v); // the postfix result is the value before the in-place dunder
							incDecValue(v, inc, line, col);
						}
					}
					DISPATCH();
				}
				OP(OP_POP_JUMP_IF_FALSE) : {
					{
						uint16_t offset = (uint16_t)((ip[0] << 8) | ip[1]);
						ip += 2;
						const Value &val = stack.back();
						bool truthy;
						if (val.type == ValueType::BOOL)
							truthy = val.bVal;
						else {
							truthy = val.isTruthy();
							if (val.type == ValueType::INSTANCE) {
								auto dunder = tryCastDunder(val, "__to_bool__", line, col, globals, methodResolver, importResolver);
								if (dunder.first)
									truthy = dunder.second.isTruthy();
							}
						}
						stackLife->kill(stack.size() - 1);
						stack.pop_back();
						if (!truthy)
							ip += offset;
					}
					DISPATCH();
				}
				OP(OP_DELETE) : {
					{
						Value refVal = pop();
						if (refVal.type != ValueType::REFERENCE || !refVal.get_ptr_safe())
							throw RuntimeError("Cannot delete a non-reference value",
								line, col);
						Value *target = refVal.get_ptr_safe();
						if (target->isConst || refVal.isConst)
							throw ConstError("Cannot delete a const value", line, col);
						if (auto *dr = dynamic_cast<DictRefObject *>(refVal.ref.get())) { // `delete d[k]` removes the key
							if (auto dd = dr->dict.lock())
								{ dd->items.erase(dr->key); ++dd->gen; }
							stack.push_back(Value::None());
							DISPATCH_SCOPED();
						}
						Value actualVal = *target;
						*target = Value::NoType();
						if (auto *pr = dynamic_cast<PropRefObject *>(refVal.ref.get())) // `delete o.f`: the references made before it must not revive the field
							if (pr->inst) {
								if (!pr->inst->fieldDel)
									pr->inst->fieldDel.reset(new unordered_map<string, unsigned>());
								++(*pr->inst->fieldDel)[pr->name];
							}
						if (auto *vr = dynamic_cast<VarRefObject *>(refVal.ref.get())) // a global: the references made before must not see a later value of the name
							if (vr->env && vr->env->exists(vr->name))
								vr->env->lookup(vr->name).delGen++;
						if (auto *sr = dynamic_cast<StackRefObject *>(refVal.ref.get())) // other references to the deleted local must not revive it
							if (auto sl = sr->life.lock())
								if (sr->index < sl->gen.size())
									sl->gen[sr->index] = 0;
						if (actualVal.type == ValueType::INSTANCE)
							deleteInstance(actualVal); // __destruct__ now, other references die
						stack.push_back(Value::None());
						if (g_hot.pendingWarning)
							raisePendingWarning(); // the destructor failed under a `catch Warning`
					}
					DISPATCH();
				}
				OP(OP_RETURN) : {
				execute_return: // <--- Safely outside the Scope Lock!
					bool shouldReturnFromVM = false;
					{
						bool interceptedByFinally = false;
						if (!frame->handlerStack.empty()) {
							ExceptionHandler &h = frame->handlerStack.back();
							if (h.finallyAddress != -1 && !h.isInsideFinally) {
								isReturning = true;
								g_hot.earlyExit = 0; // the finally block runs first: its locals do not die by the early exit
								pendingReturn = pop();
								h.isInsideFinally = true;
								ip = currentChunk->code.data() + h.finallyAddress;
								interceptedByFinally = true; // Triggers dispatch instead of return logic
							}
						}
						if (!interceptedByFinally) {
							Value result = pop();
							if (result.type == ValueType::REFERENCE) {
								auto *sr = dynamic_cast<StackRefObject *>(result.ref.get());
								if (sr && sr->index >= (size_t)frame->basePointer && sr->get_ptr() != deadRefTarget()) {
									if (taskRoot && frames.size() == 2)
										throw TransferError("a task cannot return a reference: the variable belongs to the task and dies with it (return the value, not '@')", line, col);
									throw OwnershipError("Cannot return a reference to a local variable", line, col);
								}
							}
							FunctionObject *func = frame->function;
							if (func) {
								if (func->isCtor < 0) {
									static const string ctorName = magic_methods_to_string(Magic_Methods::__construct__);
									func->isCtor = func->name == ctorName;
								}
								if (func->isCtor) {
									result = stack[frame->basePointer];
								} else {
									if (result.type == ValueType::NOTYPE) {
										if (!func->defaultRetChunks.empty()) { // chunks, not AST: survive .ymc/.yb
											result =
												executeDefault(func->defaultRetChunks.empty() ? nullptr : func->defaultRetChunks[0], line);
										} else if (func->returnType != ValueType::NOTYPE) {
											result = Value::None();
										} else {
											result = Value::None();
										}
									}
								}
								const bool ctorNone = func->isCtor && (func->returnType == ValueType::NONE || (func->returnSpec && func->returnSpec->alts.empty() && func->returnSpec->base == ValueType::NONE)); // D159: `__construct__(...) -> None` is accepted, the instance is not checked against it
								if (func->returnSpec && !ctorNone)
									enforceType(result, func->returnSpec, "the return value of '" + func->name + "'", line, col);
								if (func->returnType != ValueType::NOTYPE && !ctorNone &&
									 result.type != func->returnType &&
									 !(func->returnType == ValueType::INSTANCE && func->returnSpec && !func->returnSpec->className.empty())) { // `-> Color`: enforceType above decided
									if (result.type == ValueType::REFERENCE && result.get_ptr_safe() && result.get_ptr_safe()->type == func->returnType) {
										// Target matches returnType, keep reference!
									} else {
										bool converted = false;
										if (func->returnType == ValueType::FLOAT &&
											 result.type == ValueType::INT) {
											result = Value::Float((double)result.asInt());
											converted = true;
										} else if (func->returnType == ValueType::INT &&
													  result.type == ValueType::FLOAT) {
											if (result.fVal != std::floor(result.fVal) || std::fabs(result.fVal) >= 9.2e18)
												throw TypeError(
													"Return type mismatch in '" + func->name + "': expected " +
														typeSpecName(func->returnType) + ", got " + typeSpecName(result.type),
													line, col);
											result = Value::Int((long long)result.asFloat());
											converted = true;
										} else if (func->returnType == ValueType::BIGINT &&
													  result.type == ValueType::INT) {
											result = Value::BigInt(result.asInt());
											converted = true;
										}
										if (!converted) {
											string typeName;
											switch (func->returnType) {
											case ValueType::INT:
												typeName = "int";
												break;
											case ValueType::FLOAT:
												typeName = "float";
												break;
											case ValueType::BOOL:
												typeName = "bool";
												break;
											case ValueType::STRING:
												typeName = "string";
												break;
											case ValueType::LIST:
												typeName = "list";
												break;
											case ValueType::SET:
												typeName = "set";
												break;
											case ValueType::DICT:
												typeName = "dict";
												break;
											case ValueType::TUPLE:
												typeName = "tuple";
												break;
											case ValueType::VECTOR:
												typeName = "vector";
												break;
											case ValueType::RANGE:
												typeName = "range";
												break;
											default:
												break;
											}
											if (!typeName.empty() && globals->exists(typeName) && !(func->returnType == ValueType::INT && result.type == ValueType::BIGINT)) { // int() never takes a BigInt
												Value ctor = globals->get(typeName);
												vector<Value> args;
												if (result.type != ValueType::NONE &&
													 result.type != ValueType::NOTYPE) {
													args.push_back(result);
												}
												try {
													if (ctor.type == ValueType::NATIVE_FUNCTION) {
														auto *nat =
															static_cast<NativeFunctionObject *>(
																ctor.ref.get());
														result = nat->func(args, line, 0);
														converted = true;
													} else if (ctor.type == ValueType::OVERLOAD) {
														auto *ov = static_cast<OverloadObject *>(
															ctor.ref.get());
														for (const auto &v : ov->overloads) {
															if (v.type ==
																 ValueType::NATIVE_FUNCTION) {
																auto *nat = static_cast<
																	NativeFunctionObject *>(
																	v.ref.get());
																try {
																	result = nat->func(args, line, 0);
																	converted = true;
																	break;
																} catch (...) {
																}
															}
														}
													}
												} catch (...) {
												}
											}
										}
										if (!converted && result.type != ValueType::NONE) {
											throw TypeError(
												"Return type mismatch in '" + func->name + "': expected " +
													typeSpecName(func->returnType) +
													", got " + typeSpecName(result.type),
												line, col);
										}
									}
								}
								if (func->returnsConst)
									result.isConst = true;
								else if (result.type == ValueType::BIGINT || (!result.ref && (result.type == ValueType::INT || result.type == ValueType::FLOAT || result.type == ValueType::BOOL)))
									result.isConst = result.isLocked = false; // `return k` of a `let const k` hands out a plain number: the flags belong to the local, not to the value (`f(g())` could not assign its parameter)
								if (func->isCached) {
									if (frame->singleCacheKey.type != ValueType::NOTYPE) {
										func->singleArgCache[frame->singleCacheKey] = result;
									} else {
										func->cache[frame->cacheKey] = result;
									}
								}
							}
							int returnSlot = frame->basePointer;
							if (frame->switchedGlobals) {
								globals = std::move(globalsStack.back());
								globalsStack.pop_back();
							}
							frames.pop_back();
							if (!func) { // the frame run() itself pushed: what is below belongs to an outer run() or is the stand-in frame of a transpiled `try` (__YTryReg)
								stack.push_back(result);
								shouldReturnFromVM = true;
							} else {
								frame = &frames.back();
								ip = frame->ip;
								currentChunk = frame->function ? frame->function->chunk : &chunk;
								stackLife->kill(returnSlot);
								while ((int)stack.size() > returnSlot) // the locals die newest first, like C++ (ruling 2, 2026-12-14): __destruct__ order is observable
									stack.pop_back();
								stack.push_back(std::move(result));
							}
						}
					}
					if (shouldReturnFromVM) {
						return;
					}
					if (g_hot.pendingWarning)
						raisePendingWarning(); // a local's destructor failed as the function returned
					DISPATCH();
				}
#ifdef USE_COMPUTED_GOTOS
				// ---- quickened instructions. ip is just past the first opcode byte; the operands are those of the original sequence. ----
#define QFALLBACK()                                                                                                   \
	do {                                                                                                               \
		instruction = static_cast<OpCode>(currentChunk->quickOrig[instrStart - currentChunk->code.data()]);            \
		goto *dispatch_table[static_cast<size_t>(instruction)];                                                         \
	} while (false)
#define QPUSH(r)                                  \
	do {                                           \
		Value &t_ = stack.emplace_back();           \
		t_.type = (r).type;                         \
		if ((r).type == ValueType::INT) t_.iVal = (r).i; \
		else if ((r).type == ValueType::FLOAT) t_.fVal = (r).f; \
		else t_.bVal = (r).b;                       \
	} while (false)
#define QKILL_TEMP(idx) \
	do {                 \
		StackLife &L_ = *stackLife; \
		if (L_.any && (idx) < L_.gen.size()) L_.gen[idx] = 0; \
	} while (false)
				OP(OP_Q_GET2) : {
					{
						const Value &x = stack[frame->basePointer + ip[0]];
						const Value &y = stack[frame->basePointer + ip[2]];
						if (x.type == ValueType::REFERENCE || y.type == ValueType::REFERENCE || (isCTLE && (x.type == ValueType::NOTYPE || y.type == ValueType::NOTYPE)))
							QFALLBACK();
						push(x);
						push(y);
						ip += 3;
					}
					DISPATCH();
				}
				OP(OP_Q_LL_BIN) : {
					{
						QRes r;
						if (!quickBin(ip[3], stack[frame->basePointer + ip[0]], stack[frame->basePointer + ip[2]], r))
							QFALLBACK();
						QPUSH(r);
						ip += 4;
					}
					DISPATCH();
				}
				OP(OP_Q_LK_BIN) : {
					{
						QRes r;
						if (!quickBin(ip[3], stack[frame->basePointer + ip[0]], currentChunk->constants[ip[2]], r))
							QFALLBACK();
						QPUSH(r);
						ip += 4;
					}
					DISPATCH();
				}
				OP(OP_Q_LL_CMPJ) : {
					{
						QRes r;
						if (!quickBin(ip[3], stack[frame->basePointer + ip[0]], stack[frame->basePointer + ip[2]], r))
							QFALLBACK();
						QKILL_TEMP(stack.size());
						const uint16_t offset = (ip[5] << 8) | ip[6];
						ip += 7;
						if (!r.b)
							ip += offset;
					}
					DISPATCH();
				}
				OP(OP_Q_LK_CMPJ) : {
					{
						QRes r;
						if (!quickBin(ip[3], stack[frame->basePointer + ip[0]], currentChunk->constants[ip[2]], r))
							QFALLBACK();
						QKILL_TEMP(stack.size());
						const uint16_t offset = (ip[5] << 8) | ip[6];
						ip += 7;
						if (!r.b)
							ip += offset;
					}
					DISPATCH();
				}
				OP(OP_Q_CMPJ) : {
					{
						QRes r;
						const size_t n = stack.size();
						if (!quickBin(currentChunk->quickOrig[instrStart - currentChunk->code.data()], stack[n - 2], stack[n - 1], r))
							QFALLBACK();
						QKILL_TEMP(n - 2);
						stack.pop_back();
						stack.pop_back();
						const uint16_t offset = (ip[1] << 8) | ip[2];
						ip += 3;
						if (!r.b)
							ip += offset;
					}
					DISPATCH();
				}
				OP(OP_Q_BIN_SC_SLP) : {
					{
						QRes r;
						const size_t n = stack.size();
						if (!quickBin(currentChunk->quickOrig[instrStart - currentChunk->code.data()], stack[n - 2], stack[n - 1], r))
							QFALLBACK();
						Value &slotVal = stack[frame->basePointer + ip[2]];
						if (slotVal.isConst || slotVal.type != r.type || slotVal.ref)
							QFALLBACK();
						if (r.type == ValueType::INT) slotVal.iVal = r.i; else slotVal.fVal = r.f;
						slotVal.isAddress = false;
						QKILL_TEMP(n - 2);
						stack.pop_back();
						stack.pop_back();
						ip += 3;
					}
					DISPATCH();
				}
				OP(OP_Q_BIN_SC_CT_SLP) : {
					{
						QRes r;
						const size_t n = stack.size();
						if (!quickBin(currentChunk->quickOrig[instrStart - currentChunk->code.data()], stack[n - 2], stack[n - 1], r))
							QFALLBACK();
						const TypeSpec &ts = *currentChunk->typeSpecs[ip[2]];
						Value &slotVal = stack[frame->basePointer + ip[5]];
						if (r.type != ts.base || !ts.isPlain() || ts.isRef || slotVal.isConst || slotVal.type != r.type || slotVal.ref)
							QFALLBACK();
						if (r.type == ValueType::INT) slotVal.iVal = r.i; else slotVal.fVal = r.f;
						slotVal.isAddress = false;
						QKILL_TEMP(n - 2);
						stack.pop_back();
						stack.pop_back();
						ip += 6;
					}
					DISPATCH();
				}
				OP(OP_Q_SC_SLP) : {
					{
						const Value &nv = stack.back();
						Value &slotVal = stack[frame->basePointer + ip[1]];
						if (!(nv.type == ValueType::INT || nv.type == ValueType::FLOAT || nv.type == ValueType::BOOL) || nv.ref || slotVal.isConst || slotVal.type != nv.type || slotVal.ref)
							QFALLBACK();
						slotVal.iVal = nv.iVal;
						slotVal.isAddress = nv.isAddress;
						QKILL_TEMP(stack.size() - 1);
						stack.pop_back();
						ip += 2;
					}
					DISPATCH();
				}
				OP(OP_Q_SC_CT_SLP) : {
					{
						const Value &nv = stack.back();
						const TypeSpec &ts = *currentChunk->typeSpecs[ip[1]];
						Value &slotVal = stack[frame->basePointer + ip[4]];
						if (!(nv.type == ValueType::INT || nv.type == ValueType::FLOAT || nv.type == ValueType::BOOL) || nv.ref || nv.type != ts.base || !ts.isPlain() || ts.isRef ||
							 slotVal.isConst || slotVal.type != nv.type || slotVal.ref)
							QFALLBACK();
						slotVal.iVal = nv.iVal;
						slotVal.isAddress = nv.isAddress;
						QKILL_TEMP(stack.size() - 1);
						stack.pop_back();
						ip += 5;
					}
					DISPATCH();
				}
				OP(OP_Q_POP_LOOP) : {
					{
						if (stack.empty())
							QFALLBACK();
						stackLife->kill(stack.size() - 1);
						stack.pop_back();
						const uint16_t offset = (ip[1] << 8) | ip[2];
						ip += 3;
						ip -= offset;
						YLANG_BACKEDGE_TICK(false);
						if (g_hot.gcAllocCount > 50000 && !g_vmGcOff && taskCtx().activeVMs.size() == 1 && (!g_concGcSafe || g_concGcSafe()) && !isCTLE) {
							gc_collect();
						}
					}
					DISPATCH();
				}
				OP(OP_Q_GETVAR_CALL) : {
					{
						const uint8_t nameIndex = ip[0];
						auto &cache = currentChunk->globalCache;
						if (cache.size() <= nameIndex)
							cache.resize(currentChunk->constants.size());
						Chunk::GlobalSlot &slot = cache[nameIndex];
						if (!slot.var || slot.shape != g_envShape || slot.env != globals.get())
							QFALLBACK();
						Var &v = *slot.var;
						if (v.alias || v.value.type != ValueType::FUNCTION || g_hot.gcAllocCount > 50000 || (long)frames.size() >= g_maxCallDepth || stack.size() >= stackLimit)
							QFALLBACK();
						if (!inlineCall(static_cast<FunctionObject *>(v.value.ref.get()), ip[2], ip + 3))
							QFALLBACK();
					}
					DISPATCH();
				}
#undef QFALLBACK
#undef QPUSH
#undef QKILL_TEMP
#endif
				OP(OP_MULTI_SET) : OP(OP_AND) : OP(OP_OR) : OP(OP_IN) : OP(OP_DECREMENT) : OP(OP_PRE_INCREMENT) : OP(OP_PRE_DECREMENT) : OP(OP_BUILD_FILE) : OP(OP_BREAK) : OP(OP_CONTINUE) : OP(OP_SKIP) : {
					// the early-exit marks of a program that spawns (see compiler.cpp BREAK / RETURN) share this cold block with the unimplemented opcodes
					switch (static_cast<OpCode>(ip[-1])) {
					case OpCode::OP_BREAK: markEarlyExit(1, false); DISPATCH();
					case OpCode::OP_SKIP: markEarlyExit(1, true); DISPATCH();
					case OpCode::OP_CONTINUE:
						markEarlyExit(0, false);
						if (g_hot.pendingWarning)
							raisePendingTasks();
						DISPATCH();
					default: break;
					}
					throw InternalError("Optimized or unimplemented OpCode was executed!", line, col);
					DISPATCH();
				}
#ifndef USE_COMPUTED_GOTOS
			default:
				throw UnexpectedTokenError("Unknown OpCode encountered", line, col);
#endif
			}
		} catch (LangError &e) {
			handleLangError(e, true);
		}
	}
}

