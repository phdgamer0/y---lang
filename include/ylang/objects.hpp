#pragma once
#ifdef _MSC_VER
#include "msvc_compat.hpp" // the GCC builtins used below; libraries do not get the /FI of y---lang's own targets (found next to this header, whatever -I the library uses)
#endif
#ifndef YLANG_OBJECTS_HPP
#define YLANG_OBJECTS_HPP
#include "ylang/abi.hpp"
#include "ylang/library_host.hpp"
#include "bytes_kit.hpp"
#include "ordtable.hpp"
#include "stable_sort.hpp"
#include <charconv>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "ast.hpp"
#include "errors.hpp"
#include "lexer.hpp"
#include "parser.hpp"
#include "types.hpp"

struct Env;
struct HeapObject;
struct BigIntObject;
struct ErrorObject;
struct ClassObject;
struct InstanceObject;
// two's-complement wrap without signed-overflow UB; callers detect overflow from the sign bits and promote to BigInt
inline long long wrapAdd(long long a, long long b) { return (long long)((unsigned long long)a + (unsigned long long)b); }
inline long long wrapSub(long long a, long long b) { return (long long)((unsigned long long)a - (unsigned long long)b); }
inline long long wrapMul(long long a, long long b) { return (long long)((unsigned long long)a * (unsigned long long)b); }
using NativeFunc = std::function<Value(const std::vector<Value> &, int, int)>;
using Inspector = std::function<std::string(const Value &)>;
void tuneAllocator(); // called once when a program starts (src/objects.cpp)
struct ValueHash {
	std::size_t operator()(const Value &v) const;
};
struct ValueEqual {
	bool operator()(const Value &a, const Value &b) const;
};
using ValueMap = OrdMap<Value, Value, ValueHash, ValueEqual>;
using ValueSet = OrdSet<Value, ValueHash, ValueEqual>;
struct Value {
	ValueType type = ValueType::NOTYPE;
	bool isConst = false;
	bool isLocked = false;
#ifdef VM_DEBUG_MODE
	std::string __DEBUGGING__NAME__ = "";
#endif
	bool isAddress = false; // an INT made by pInt: print it as an address
	uint8_t fw = 0;			// FIXED only: the kind (FW_*, see fixed.hpp) | FW_PROMOTE; sits in the padding byte, Value stays 32 bytes
	bool frozen = false;	// a REFERENCE: const because of the place it refers to (pointAgain), not by its own `let const`. An INSTANCE: the object stays const (no property change, no mutating method) but the variable holding it may be rebound (`let acc = constParam`)
	union { // a value is a scalar or a raw reference, never both
		long long iVal;
		double fVal;
		bool bVal;
		Value *ptr;
		void *adress;
	};
	std::shared_ptr<HeapObject> ref;
	Value() = default;
	Value(const Value &) = default;
	Value(Value &&) noexcept = default;
	// Assignment frees the old object only after this value is completely overwritten. Freeing an instance runs its
	// __destruct__, which is user code and may read or write this very slot (a global, a field, a list element):
	// the default member-wise assignment released the old object while `ref` still pointed at it.
	Value &operator=(const Value &o) noexcept { // (noexcept like the implicit one: otherwise every store in VM::run becomes a call that may throw, and its unwind table grows so much that raising an error takes three times as long)
		std::shared_ptr<HeapObject> incoming = o.ref; // (o may be this value, or live inside the object that dies)
		std::shared_ptr<HeapObject> dying = std::move(ref);
		type = o.type;
		isConst = o.isConst;
		isLocked = o.isLocked;
#ifdef VM_DEBUG_MODE
		__DEBUGGING__NAME__ = o.__DEBUGGING__NAME__;
#endif
		isAddress = o.isAddress;
		fw = o.fw;
		frozen = o.frozen;
		std::memcpy(&iVal, &o.iVal, sizeof(iVal)); // the whole union
		ref = std::move(incoming);
		return *this;
	}
	Value &operator=(Value &&o) noexcept {
		std::shared_ptr<HeapObject> incoming = std::move(o.ref);
		std::shared_ptr<HeapObject> dying = std::move(ref);
		type = o.type;
		isConst = o.isConst;
		isLocked = o.isLocked;
#ifdef VM_DEBUG_MODE
		__DEBUGGING__NAME__ = std::move(o.__DEBUGGING__NAME__);
#endif
		isAddress = o.isAddress;
		fw = o.fw;
		frozen = o.frozen;
		std::memcpy(&iVal, &o.iVal, sizeof(iVal));
		ref = std::move(incoming);
		return *this;
	}
	static Value Reference(Value *p, std::shared_ptr<HeapObject> owner);
	static Value Int(long long v, bool locked = false, bool isConst = false);
	static Value pInt(void *v, bool locked = false, bool isConst = false);
	static Value BigInt(long long n);
	static Value BigInt(std::vector<uint32_t> chunks, bool isNegative);
	static Value BigInt(std::shared_ptr<BigIntObject> obj);
	static Value BigInt(const std::string &str);
	static Value Float(double v, bool locked = false, bool isConst = false);
	static Value Fixed(uint8_t kind, long long bits); // bits: sign-extended (signed kinds) or zero-extended (unsigned); floats use FixedFloat
	static Value FixedFloat(uint8_t kind, double v);
	bool isFixed() const { return type == ValueType::FIXED; }
	static Value Bool(bool v, bool locked = false, bool isConst = false);
	static Value String(const string &v, bool locked = false,
		bool isConst = false);
	static Value String(string &&v);
	static Value None();
	static Value NoType();
	static Value List();
	static Value Bytes(std::vector<uint8_t> data = {});
	static Value List(const std::vector<Value> &elems, bool locked = false,
		bool isConst = false);
	static Value Range(double s, double e, double st, bool si, bool ei, bool f,
		bool locked = false, bool isConst = false);
	static Value Set();
	static Value Set(const ValueSet &elems, bool locked = false);
	static Value Tuple(const std::vector<Value> &elems, bool locked = false);
	static Value Dict(const ValueMap &m, bool locked = false);
	static Value Paired(const std::vector<std::pair<Value, Value>> &p);
	static Value Native(NativeFunc f);
	static Value Overload(const Value &first);
	static Value Omit();
	static Value File(const string &path);
	static Value Slice(Value s, Value e, Value p);
	static Value Vector(const std::vector<Value> &elems);
	static Value Error(std::shared_ptr<ErrorObject> e);
	static Value Class(const string &name);
	static Value Instance(Value classObj);
	static Value FromExisting(std::shared_ptr<HeapObject> existingRef, ValueType type);
	bool isTruthy() const;
	bool strictEquals(const Value &other) const;
	bool looseEquals(const Value &other) const;
	bool isNumber() const;
	long long asInt() const;
	void *aspInt() const;
	double asFloat() const;
	bool asBool() const;
	const string &asString() const;
	bool sameType(const Value &other) const { return type == other.type; }

	Value *get_ptr_safe() const; // throws ReferenceError for a dead reference
	Value *get_ptr_probe() const; // like get_ptr_safe, but a dead reference gives deadRefTarget()
};
// Everything the interpreter keeps between calls that belongs to ONE running task: the cycle-collector list, the recursion
// guards of every deep walk (print, compare, hash, copy, free, mark), the destructor state, the warning position, the random
// generator. TaskHot (below) is the part read on hot paths; TaskCtx the containers. It used to be spread over `static thread_local` locals
// and globals; one object makes it possible to give every task its own (concurrency proposal, phase 1). Today there is one context (the main task) and `g_taskCtx` always
// points at it: a later scheduler switches the pointer (and the hot state) when it switches tasks. Not part of it: caches owned by code objects (Chunk, shared
// by every task by design), the class epoch and env shape counters (process-wide invalidation stamps), configuration set once
// at start (g_maxCallDepth, g_scriptArgs, g_cloneDunders, g_shareInstances, g_fixedRelease) and the destructor registry.
struct VM;
// The part of a task's state that the interpreter reads on its hot paths (every allocation, call, loop turn): plain
// integers and pointers, constant-initialised, so it needs no indirection and no "is it built yet" test. `g_hot` always holds
// the state of the task that is RUNNING; a scheduler saves it into the old task's TaskCtx::saved and loads the new task's
// when it switches (TaskCtx::suspend / resume). With one task, `g_hot` is that task's state for the whole run.
struct TaskHot {
	// cycle collector: every HeapObject is linked here when it is made
	HeapObject *gcHead = nullptr;
	int gcAllocCount = 0;
	int gcDeleteCount = 0;
	HeapObject *gcCursor = nullptr; // sweep position; ~HeapObject advances it so deleting the current node is safe
	HeapObject *gcKillTarget = nullptr; // set only while `delete` sweeps the program for references to the deleted object
	// recursion guards (each pairs a depth with a limit that raises RecursionError or cuts the walk)
	int runDepth = 0; // VM::run() nested through natives and dunders
	int nestDepth = 0; // NestGuard: print, string, copy, compare, sum over nested containers
	int eqDepth = 0; // Value::strictEquals
	int hashDepth = 0, hashInstDepth = 0; // hashing of containers and of objects met inside objects
	int instTextDepth = 0; // __display__ calling itself
	int freeDepth = 0; // freeDeep: container chains freed past a depth are parked in TaskCtx::freeBacklog
	int markDepth = 0; // VM::markObject
	bool markDraining = false;
	int destroyDepth = 0; // instance fields freed past a depth are parked in TaskCtx::destroyBacklog
	int destructorDepth = 0; // > 0 while a __destruct__ runs: no sweeping of the VM stacks from inside (they may be mid-resize)
	bool pendingWarning = false; // a destructor failed under a `catch Warning`, or a task failed at a scope exit: VM::raisePendingWarning() throws it
	bool shielded = false; // the task is cancelled and cleans up (a finally block, a `catch CancelledError` body, a __destruct__): its waits are not cancelled (src/conc.cpp)
	bool shieldBefore = false; // `shielded` when the try statement was entered whose handler or finally block starts now (OP_SHIELD_BEGIN)
	int unwinding = 0; // > 0 while the VM drops the stack for an error that a handler takes (a task handle that dies then cancels its task)
	int warnLine = 0, warnCol = 0; // where the VM is, for a warning raised below it with no position of its own (printWarning)
	// preemption budget (phase 1 measurement only: counted at loop back-edges when built with -DYLANG_BACKEDGE_BUDGET, never read otherwise)
	int backedgeBudget = 10000;
	long backedgeExpiries = 0;
	int earlyExit = 0; // > 0 while a `return` / `break` / `continue` drops the locals of a program that spawns (OP_BREAK .. OP_CONTINUE): a task handle that dies then cancels its task
};
// N2 (D197): the hot state and the context of the running task are per OS thread (a native program that runs several workers has VM objects on each of them: every HeapObject links
// itself into the collector list of the thread that makes it, and a value never crosses workers except by the transfer rules). The VM itself runs one thread, where it is the same variable
// as before. MSVC keeps the plain global (a thread_local inline variable cannot be exported from the executable to a library DLL): there a native program uses one worker.
#if defined(_MSC_VER)
#define YLANG_VM_TLS
#else
#if defined(__linux__) && (defined(__GNUC__) || defined(__clang__))
#define YLANG_VM_TLS thread_local __attribute__((tls_model("initial-exec"))) // one %fs load, no __tls_get_addr in libylang_core.so (measured: +1.6% instructions with the general-dynamic model)
#else
#define YLANG_VM_TLS thread_local
#endif
#define YLANG_BRIDGE_MT 1
#endif
YLANG_SHARED_PER_THREAD(YLANG_VM_TLS TaskHot, g_hot, );

struct TaskCtx {
	TaskHot saved; // the hot state while this task is not running
	void suspend() { saved = g_hot; }
	void resume() { g_hot = saved; }
	std::vector<VM *> activeVMs; // the VMs running on this task, outermost first (nested ones run dunders and native callbacks)
	std::set<std::pair<const void *, const void *>> eqActive; // container pairs being compared (a list holding itself)
	std::unordered_set<const HeapObject *> replActive; // REPL echo of a container holding itself
	std::unordered_set<const HeapObject *> toStringActive; // valueToString of a container holding itself
	std::vector<std::shared_ptr<void>> freeBacklog;
	std::vector<HeapObject *> markPending;
	std::vector<std::unordered_map<std::string, Value>> destroyBacklog;
	std::vector<const HeapObject *> copying; // objects whose __copy__ is running (binding the receiver is not a new copy)
	std::unique_ptr<LangError> pendingDestructorWarning; // a destructor's error that a `catch Warning` will take
	Value tomb; // what a dead reference reads and writes
	// Random: one generator per task, seeded from std::random_device on first use
	void seedRng(uint32_t s) { // a task under --deterministic: a generator derived from the process seed and its id
		gen.seed(s);
		rngReady = true;
	}
	std::mt19937 &rng() {
		if (!rngReady) {
			std::random_device rd;
			gen.seed(rd());
			rngReady = true;
		}
		return gen;
	}

private:
	std::mt19937 gen;
	bool rngReady = false;
};
// the main task's context lives for the whole process (never destroyed: objects freed during static destruction still touch it)
// made on first use, not by a static initialiser: another translation unit may allocate a HeapObject before this one's initialisers ran
YLANG_SHARED_PER_THREAD(YLANG_VM_TLS TaskCtx *, g_taskCtx, = nullptr);
// concurrency (src/conc.cpp), all null until the first spawn: every live task's context (the cycle collector marks from all of them: one
// heap and one collector list serve every task at one worker), a hook marking what tasks and sync objects hold, and the test "may a collection run now"
inline std::vector<TaskCtx *> *g_allCtx = nullptr;
inline void (*g_concMarkRoots)(VM &) = nullptr;
inline void (*g_concMarkInstance)(VM &, InstanceObject *) = nullptr;
inline bool (*g_concGcSafe)() = nullptr;
inline void (*g_concMergeUnwound)(LangError &) = nullptr; // an error is about to be handled: the errors of tasks that failed while its scope unwound join it in an AggregateError
inline void (*g_concRaisePending)() = nullptr; // throws the error(s) of tasks that failed at a scope exit, if any
TaskCtx *taskCtxInit(); // objects.cpp
inline TaskCtx &taskCtx() {
	TaskCtx *c = g_taskCtx;
	if (__builtin_expect(!c, 0))
		c = taskCtxInit();
	return *c;
}

YLANG_SHARED(bool, g_vmGcOff, = false); // the VM's cycle collector marks from one thread's roots: off in a native program, whose objects then stay out of its list too (several workers make and free them)
struct HeapObject {
	ValueType type;
	bool typeLocked = false;
	bool gc_marked = false;
	HeapObject *gc_next = nullptr;
	HeapObject *gc_prev = nullptr;

	void gcLink() {
		if (g_vmGcOff)
			return;
		if (g_hot.gcHead) {
			g_hot.gcHead->gc_prev = this;
			this->gc_next = g_hot.gcHead;
		}
		g_hot.gcHead = this;
		g_hot.gcAllocCount++;
	}

	HeapObject(ValueType t, bool locked = false) : type(t), typeLocked(locked) {
		gcLink();
	}

	HeapObject(const HeapObject &other) : type(other.type), typeLocked(other.typeLocked) {
		gcLink();
	}

	HeapObject(HeapObject &&other) noexcept : type(other.type), typeLocked(other.typeLocked) {
		gcLink();
	}

	HeapObject &operator=(const HeapObject &other) {
		if (this != &other) {
			type = other.type;
			typeLocked = other.typeLocked;
		}
		return *this;
	}

	HeapObject &operator=(HeapObject &&other) noexcept {
		if (this != &other) {
			type = other.type;
			typeLocked = other.typeLocked;
		}
		return *this;
	}

	virtual ~HeapObject() {
		if (g_hot.gcCursor == this)
			g_hot.gcCursor = gc_next;
		if (gc_prev)
			gc_prev->gc_next = gc_next;
		if (gc_next)
			gc_next->gc_prev = gc_prev;
		if (g_hot.gcHead == this)
			g_hot.gcHead = gc_next;
		g_hot.gcDeleteCount++;
	}
	virtual void breakCycles() {}
};
// a container chain far deeper than the C stack frees recursively: past a depth the elements are parked and freed by the outermost destructor instead
template <class C> void freeDeep(C &c) {
	int &depth = g_hot.freeDepth;
	auto &backlog = taskCtx().freeBacklog;
	if (depth >= 200) {
		backlog.push_back(std::make_shared<C>(std::move(c)));
		return;
	}
	depth++;
	// front to back on every platform (ruling 2026-12-14 destruct order): libc++'s clear() destroys back to front
	if constexpr (std::is_same_v<typename C::value_type, Value>)
		for (auto &v : c) v = Value();
	c.clear();
	if (depth == 1)
		while (!backlog.empty()) {
			auto b = std::move(backlog.back());
			backlog.pop_back();
			b.reset();
		}
	depth--;
}
struct StringObject : HeapObject {
	string value;
	bool literal = false; // lives in a constant pool: in-place methods must work on a copy
	StringObject(const string &v, bool locked = false)
		 : HeapObject(ValueType::STRING, locked), value(v) {}
	StringObject(string &&v) : HeapObject(ValueType::STRING), value(std::move(v)) {}
};
// A list's storage. `gen` changes whenever elements can vanish or shift, so a reference
// made earlier (`@list[i]`) can tell it is dead instead of coming back to life when the list regrows.
struct ElemVec : std::vector<Value> {
	using Base = std::vector<Value>;
	unsigned gen = 0;
	ElemVec() = default;
	ElemVec(const Base &v) : Base(v) {}
	ElemVec(const ElemVec &o) : Base(o) {}
	// moving must really empty the source: the GC breaks cycles by moving a list's elements out of it
	ElemVec(ElemVec &&o) noexcept : Base(std::move(static_cast<Base &>(o))) { o.gen++; }
	// (assignment swaps the new contents in, so the old elements are freed after the list is consistent: see pop_back)
	ElemVec &operator=(ElemVec &&o) noexcept { Base dying(std::move(static_cast<Base &>(o))); Base::swap(dying); gen++; o.gen++; return *this; }
	ElemVec &operator=(const ElemVec &o) { Base dying(o); Base::swap(dying); gen++; return *this; }
	ElemVec &operator=(const Base &v) { Base dying(v); Base::swap(dying); gen++; return *this; }
	ElemVec &operator=(Base &&v) { Base dying(std::move(v)); Base::swap(dying); gen++; return *this; }
	// Elements that leave the list are moved out first and freed only when the list is consistent again:
	// freeing an instance runs its __destruct__, which is user code and may read or change this very list.
	void pop_back() {
		Value dying = std::move(Base::back());
		Base::pop_back();
		gen++;
	}
	void clear() {
		Base dying;
		Base::swap(dying);
		gen++;
	}
	void resize(size_t n) {
		Base dying;
		if (n < size())
			dying.assign(std::make_move_iterator(begin() + n), std::make_move_iterator(end()));
		Base::resize(n);
		gen++;
	}
	void resize(size_t n, const Value &v) {
		Base dying;
		if (n < size())
			dying.assign(std::make_move_iterator(begin() + n), std::make_move_iterator(end()));
		Base::resize(n, v);
		gen++;
	}
	iterator erase(const_iterator pos) { return erase(pos, pos + 1); }
	iterator erase(const_iterator first, const_iterator last) {
		gen++;
		iterator f = begin() + (first - cbegin()), l = begin() + (last - cbegin());
		Base dying(std::make_move_iterator(f), std::make_move_iterator(l));
		return Base::erase(f, l);
	}
	template <class... A> iterator insert(A &&...a) { gen++; return Base::insert(std::forward<A>(a)...); }
	template <class... A> void assign(A &&...a) {
		gen++;
		Base fresh;
		fresh.assign(std::forward<A>(a)...);
		Base::swap(fresh);
	}
	void swap(Base &o) { gen++; Base::swap(o); }
};
struct ListObject : HeapObject {
	ElemVec elements;
	std::shared_ptr<TypeSpec> elemSpec; // set once bound to a typed name: writes must fit it
	ListObject() : HeapObject(ValueType::LIST) {}
	ListObject(const std::vector<Value> &elems, bool locked = false)
		 : HeapObject(ValueType::LIST, locked), elements(elems) {}
	~ListObject() override { freeDeep(elements); }
	void breakCycles() override { auto t_ = std::move(elements); }
};
struct BytesObject : HeapObject { // `bytes`: a mutable array of uint8, one byte per element (a list[uint8] costs 32)
	std::vector<uint8_t> data;
	BytesObject() : HeapObject(ValueType::BYTES) {}
	explicit BytesObject(std::vector<uint8_t> d) : HeapObject(ValueType::BYTES), data(std::move(d)) {}
};
struct RangeObject : HeapObject {
	double start, end, step;
	bool startInclusive, endInclusive, isFloat, isValid;
	RangeObject(double s, double e, double st, bool si, bool ei, bool f,
		bool valid, bool locked = false)
		 : HeapObject(ValueType::RANGE, locked),
			start(s),
			end(e),
			step(st),
			startInclusive(si),
			endInclusive(ei),
			isFloat(f),
			isValid(valid) {}
};
// the k-th value of a range (k from 0): start + step * k computed fresh each time, so loops, list(range()), sum() and indexing agree (ruling 10, 2026-12-14)
inline double rangeNth(const RangeObject *r, long long k) { return r->start + r->step * (double)(k + (r->startInclusive ? 0 : 1)); }
struct SetObject : HeapObject {
	ValueSet elements;
	std::shared_ptr<TypeSpec> elemSpec; // set once bound to a typed name: writes must fit it
	SetObject() : HeapObject(ValueType::SET) {}
	SetObject(const ValueSet &e,
		bool locked = false)
		 : HeapObject(ValueType::SET, locked), elements(e) {}
	~SetObject() override { freeDeep(elements); }
	void breakCycles() override { auto t_ = std::move(elements); }
};
struct TupleObject : HeapObject {
	std::vector<Value> elements;
	TupleObject() : HeapObject(ValueType::TUPLE) {}
	TupleObject(const std::vector<Value> &elems, bool locked = false)
		 : HeapObject(ValueType::TUPLE, locked), elements(elems) {}
	~TupleObject() override { freeDeep(elements); }
	void breakCycles() override { auto t_ = std::move(elements); }
};
struct DictObject : HeapObject {
	ValueMap items;
	std::shared_ptr<TypeSpec> elemSpec; // set once bound to a typed name: writes must fit it
	unsigned gen = 0;						  // bumped when a key is removed: references to the old entries stay dead
	bool isModule = false;				  // what `import "f.ymm"` gives: `mod.f(...)` calls the member through the VM
	std::weak_ptr<Env> moduleEnv;		  // the module's globals: `mod.x` reads the current value, not the one from import time
	void refreshModule(const Value &key); // (src/objects.cpp)
	void refreshModuleAll();				  // printing a module shows current values
	DictObject() : HeapObject(ValueType::DICT) {}
	DictObject(const ValueMap &m,
		bool locked = false)
		 : HeapObject(ValueType::DICT, locked), items(m) {}
	~DictObject() override { freeDeep(items); }
	void breakCycles() override { auto t_ = std::move(items); }
};
struct PairedObject : HeapObject {
	std::vector<std::pair<Value, Value>> pairs;
	bool pct = false; // made by `%name = value`: a named argument (a built-in method resolves it by the names of its signature), not a pair
	bool plain = false; // made by pair(): an ordinary value, not a keyword-argument pack
	PairedObject(const std::vector<std::pair<Value, Value>> &p)
		 : HeapObject(ValueType::PAIRED), pairs(p) {}
	void breakCycles() override { auto t_ = std::move(pairs); }
};
struct NativeFunctionObject : HeapObject {
	NativeFunc func;
	std::string name; // set only by transpiled programs for their user functions: prints as <function name>
	std::vector<Value> held; // values the closure in `func` captures (a bound method's object): the GC cannot see inside a std::function
	NativeFunctionObject(NativeFunc f)
		 : HeapObject(ValueType::NATIVE_FUNCTION), func(f) {}
	void breakCycles() override {
		auto f_ = std::move(func);
		auto h_ = std::move(held);
	}
};
struct OverloadObject : HeapObject {
	std::vector<Value> overloads;
	std::unordered_map<std::size_t, Value> signatureCache;
	OverloadObject(const Value &v) : HeapObject(ValueType::OVERLOAD) {
		overloads.push_back(v);
	}
	void breakCycles() override {
		auto a_ = std::move(overloads);
		auto b_ = std::move(signatureCache);
	}
};
struct FileObject : HeapObject {
	std::fstream stream;
	string path;
	bool isOpen;
	// FileStream.Open(path, flags...): what the handle may do. The old one-argument Open is read/write, binary stream, no flags.
	std::ios::openmode mode = std::ios::in | std::ios::out | std::ios::binary;
	long long flags = 0; // the FileStream flag bits it was opened with (0: opened the old way)
	std::atomic<bool> busy{false}; // concFileOp: an operation of this stream runs on a helper thread (one at a time)
	bool canRead = true, canWrite = true, append = false, binary = false, buffered = false; // buffered: Mode.BUFFERED, write() does not flush
	FileObject(const string &p) : HeapObject(ValueType::FILE), path(p) {
		stream.open(p, mode);
		isOpen = stream.is_open();
	}
	FileObject(const string &p, std::ios::openmode m) : HeapObject(ValueType::FILE), path(p), mode(m) {
		stream.open(p, mode);
		isOpen = stream.is_open();
	}
	void Reset() {
		stream.close();
		stream.open(path, mode | std::ios::in | std::ios::out | std::ios::trunc);
		isOpen = stream.is_open();
	}
	// before a read: it goes on where the last one stopped, also after the end of the file (another handle may have written more since)
	void again() {
		stream.clear();
#ifdef _LIBCPP_VERSION // its buffer reads through a FILE, which remembers the end of the file until a seek
		if (stream.rdbuf()->in_avail() <= 0)
			stream.rdbuf()->pubseekoff(0, std::ios::cur);
#endif
	}
	// RAII: the handle closes when its last reference dies, Close() is optional
	~FileObject() override {
		if (isOpen)
			stream.close();
	}
};
// methods of a file object, shared by the VM and the native backend (src/methods.cpp)
void fileGate(const Value &file, const string &method, int line, int col);
bool fileOp(const Value &file, const string &method, const Value *args, size_t n, int line, int col, Value &out);
bool fileWriteBytes(const Value &file, const string &method, const Value *args, size_t n, int line, int col, Value &out);
struct SliceObject : HeapObject {
	Value start;
	Value end;
	Value step;
	SliceObject(Value s, Value e, Value p)
		 : HeapObject(ValueType::SLICE), start(s), end(e), step(p) {}
};
struct VectorObject : HeapObject {
	vector<Value> elements;
	unsigned gen = 0; // bumped when elements change places (vector_reversal): references to positions made before are dead
	std::shared_ptr<TypeSpec> elemSpec; // set once bound to a typed name: writes must fit it
	VectorObject(const vector<Value> &e)
		 : HeapObject(ValueType::VECTOR), elements(e) {}
	void breakCycles() override { auto t_ = std::move(elements); }
};
struct BigIntObject : HeapObject {
	std::vector<uint32_t> chunks;
	bool isNegative;
	BigIntObject(long long n) : HeapObject(ValueType::BIGINT) { // inline: a library on Windows has no ymm to call
		isNegative = n < 0;
		unsigned long long mag = isNegative ? 0ULL - (unsigned long long)n : (unsigned long long)n; // -n overflows for the smallest int
		if (mag == 0)
			chunks.push_back(0);
		while (mag > 0) {
			chunks.push_back((uint32_t)(mag & 0xFFFFFFFF));
			mag >>= 32;
		}
	}
	BigIntObject(std::vector<uint32_t> c, bool neg)
		 : HeapObject(ValueType::BIGINT), chunks(c), isNegative(neg) {
		trim();
	}
	void trim() {
		while (chunks.size() > 1 && chunks.back() == 0)
			chunks.pop_back();
		if (chunks.size() == 1 && chunks[0] == 0)
			isNegative = false;
	}
	bool operator==(const BigIntObject &other) const {
		return isNegative == other.isNegative && chunks == other.chunks;
	}
	// the value as a 64-bit int when it fits (a BigInt that holds a small value is `===` and hashes like that int)
	bool fitsInt64(long long &out) const {
		if (chunks.size() > 2)
			return false;
		unsigned long long mag = chunks[0] | (chunks.size() > 1 ? (unsigned long long)chunks[1] << 32 : 0ULL);
		if (isNegative ? mag > 0x8000000000000000ULL : mag > 0x7FFFFFFFFFFFFFFFULL)
			return false;
		out = isNegative ? (long long)(0ULL - mag) : (long long)mag;
		return true;
	}
	bool operator<(const BigIntObject &other) const;
	bool operator>(const BigIntObject &other) const { return other < *this; }
	bool absLess(const BigIntObject &other) const {
		if (chunks.size() != other.chunks.size())
			return chunks.size() < other.chunks.size();
		for (int i = (int)chunks.size() - 1; i >= 0; i--)
			if (chunks[i] != other.chunks[i])
				return chunks[i] < other.chunks[i];
		return false;
	}
	BigIntObject absAdd(const BigIntObject &other) const;
	BigIntObject absSub(const BigIntObject &other) const;
	BigIntObject operator+(const BigIntObject &other) const;
	BigIntObject operator-(const BigIntObject &other) const;
	static std::vector<uint32_t> karatsubaMul(const std::vector<uint32_t> &A, const std::vector<uint32_t> &B);

	BigIntObject operator*(const BigIntObject &other) const {
		return BigIntObject(karatsubaMul(chunks, other.chunks), isNegative != other.isNegative);
	}
	std::pair<BigIntObject, BigIntObject> divMod(const BigIntObject &other) const;
	BigIntObject operator/(const BigIntObject &other) const {
		return divMod(other).first;
	}
	BigIntObject operator%(const BigIntObject &other) const {
		return divMod(other).second;
	}
	void lshift(int shift);
	void setBit(int n) {
		int chunkIdx = n / 32;
		int bitIdx = n % 32;
		if ((size_t)chunkIdx >= chunks.size())
			chunks.resize(chunkIdx + 1, 0);
		chunks[chunkIdx] |= (1U << bitIdx);
	}
	BigIntObject operator&(const BigIntObject &other) const;
	BigIntObject operator|(const BigIntObject &other) const;
	BigIntObject operator^(const BigIntObject &other) const;
	BigIntObject operator<<(long long shift) const;
	BigIntObject operator>>(long long shift) const;
	static Value add(Value a, Value b) {
		BigIntObject tempA(0), tempB(0);
		BigIntObject *ba = (a.type == ValueType::BIGINT)
									 ? static_cast<BigIntObject *>(a.ref.get())
									 : &(tempA = BigIntObject(a.asInt()));
		BigIntObject *bb = (b.type == ValueType::BIGINT)
									 ? static_cast<BigIntObject *>(b.ref.get())
									 : &(tempB = BigIntObject(b.asInt()));
		return Value::BigInt(std::make_shared<BigIntObject>(*ba + *bb));
	}
	static Value sub(Value a, Value b) {
		BigIntObject tempA(0), tempB(0);
		BigIntObject *ba = (a.type == ValueType::BIGINT)
									 ? static_cast<BigIntObject *>(a.ref.get())
									 : &(tempA = BigIntObject(a.asInt()));
		BigIntObject *bb = (b.type == ValueType::BIGINT)
									 ? static_cast<BigIntObject *>(b.ref.get())
									 : &(tempB = BigIntObject(b.asInt()));
		return Value::BigInt(std::make_shared<BigIntObject>(*ba - *bb));
	}
	static Value mul(Value a, Value b) {
		BigIntObject tempA(0), tempB(0);
		BigIntObject *ba = (a.type == ValueType::BIGINT)
									 ? static_cast<BigIntObject *>(a.ref.get())
									 : &(tempA = BigIntObject(a.asInt()));
		BigIntObject *bb = (b.type == ValueType::BIGINT)
									 ? static_cast<BigIntObject *>(b.ref.get())
									 : &(tempB = BigIntObject(b.asInt()));
		return Value::BigInt(std::make_shared<BigIntObject>(*ba * *bb));
	}
	static Value div(Value a, Value b) {
		BigIntObject tempA(0), tempB(0);
		BigIntObject *ba = (a.type == ValueType::BIGINT)
									 ? static_cast<BigIntObject *>(a.ref.get())
									 : &(tempA = BigIntObject(a.asInt()));
		BigIntObject *bb = (b.type == ValueType::BIGINT)
									 ? static_cast<BigIntObject *>(b.ref.get())
									 : &(tempB = BigIntObject(b.asInt()));
		return Value::BigInt(std::make_shared<BigIntObject>(*ba / *bb));
	}
	static Value mod(Value a, Value b) {
		BigIntObject tempA(0), tempB(0);
		BigIntObject *ba = (a.type == ValueType::BIGINT)
									 ? static_cast<BigIntObject *>(a.ref.get())
									 : &(tempA = BigIntObject(a.asInt()));
		BigIntObject *bb = (b.type == ValueType::BIGINT)
									 ? static_cast<BigIntObject *>(b.ref.get())
									 : &(tempB = BigIntObject(b.asInt()));
		return Value::BigInt(std::make_shared<BigIntObject>(*ba % *bb));
	}
	static Value bit_and(const Value &a, const Value &b) {
		BigIntObject tempA(0), tempB(0);
		BigIntObject *ba = (a.type == ValueType::BIGINT) ? static_cast<BigIntObject *>(a.ref.get()) : &(tempA = BigIntObject(a.asInt()));
		BigIntObject *bb = (b.type == ValueType::BIGINT) ? static_cast<BigIntObject *>(b.ref.get()) : &(tempB = BigIntObject(b.asInt()));
		return Value::BigInt(std::make_shared<BigIntObject>(*ba & *bb));
	}
	static Value bit_or(const Value &a, const Value &b) {
		BigIntObject tempA(0), tempB(0);
		BigIntObject *ba = (a.type == ValueType::BIGINT) ? static_cast<BigIntObject *>(a.ref.get()) : &(tempA = BigIntObject(a.asInt()));
		BigIntObject *bb = (b.type == ValueType::BIGINT) ? static_cast<BigIntObject *>(b.ref.get()) : &(tempB = BigIntObject(b.asInt()));
		return Value::BigInt(std::make_shared<BigIntObject>(*ba | *bb));
	}
	static Value bit_xor(const Value &a, const Value &b) {
		BigIntObject tempA(0), tempB(0);
		BigIntObject *ba = (a.type == ValueType::BIGINT) ? static_cast<BigIntObject *>(a.ref.get()) : &(tempA = BigIntObject(a.asInt()));
		BigIntObject *bb = (b.type == ValueType::BIGINT) ? static_cast<BigIntObject *>(b.ref.get()) : &(tempB = BigIntObject(b.asInt()));
		return Value::BigInt(std::make_shared<BigIntObject>(*ba ^ *bb));
	}
	static Value bit_shl(const Value &a, const Value &b) {
		BigIntObject tempA(0);
		BigIntObject *ba = (a.type == ValueType::BIGINT) ? static_cast<BigIntObject *>(a.ref.get()) : &(tempA = BigIntObject(a.asInt()));
		if (b.type == ValueType::BIGINT || b.asInt() > (1LL << 24)) // refuse huge results instead of hanging
			throw std::runtime_error("Integer result too large for <<");
		return Value::BigInt(std::make_shared<BigIntObject>(*ba << b.asInt()));
	}
	static Value bit_shr(const Value &a, const Value &b) {
		BigIntObject tempA(0);
		BigIntObject *ba = (a.type == ValueType::BIGINT) ? static_cast<BigIntObject *>(a.ref.get()) : &(tempA = BigIntObject(a.asInt()));
		return Value::BigInt(std::make_shared<BigIntObject>(*ba >> b.asInt()));
	}
	static Value pow(Value a, Value b);
	double toDouble() const {
		// correctly rounded: top 64 bits plus a sticky bit, then one hardware rounding
		size_t n = chunks.size();
		long long bits = (long long)(n - 1) * 32 + (32 - __builtin_clz(chunks.back() ? chunks.back() : 1));
		auto bit = [&](long long i) { return (chunks[i / 32] >> (i % 32)) & 1u; };
		int shift = bits > 64 ? (int)(bits - 64) : 0;
		unsigned long long top = 0;
		for (int k = 63; k >= 0; k--)
			top = (top << 1) | (shift + k < bits ? bit(shift + k) : 0);
		for (long long i = 0; i < shift && !(top & 1); i++)
			if (bit(i)) {
				top |= 1;
				break;
			}
		double d = std::ldexp((double)top, shift);
		return isNegative ? -d : d;
	}
};
// an integral double as an int, or a BigInt beyond 2**63 (exact: a double is mantissa * 2**shift)
inline Value bigFromDouble(double v) {
	if (std::fabs(v) < 9.2e18)
		return Value::Int((long long)v);
	int e;
	double m = std::frexp(std::fabs(v), &e);
	BigIntObject r = BigIntObject((long long)std::ldexp(m, 53)) << (e - 53);
	r.isNegative = v < 0;
	return Value::BigInt(std::make_shared<BigIntObject>(r));
}
struct ErrorObject : HeapObject {
	string errType;
	string message;
	long long code;
	int line, col;
	ErrorObject(string type, string msg, long long co, int l, int c)
		 : HeapObject(ValueType::ERROR),
			errType(type),
			message(msg),
			code(co),
			line(l),
			col(c) {}
	string toString() const { return errType + ": " + message; }
};
// bumped whenever any class changes shape (method/field declared or replaced, MRO recomputed, class freed):
// per-site attribute caches remember the epoch they were filled in and are dead once it moves
YLANG_SHARED(std::atomic<uint64_t>, g_classEpoch, {1}); // bumped when a class changes (rare); atomic because a native program's workers run VM code under the bridge lock but free VM values outside it
// a Value::ref that points at an object owned elsewhere (a class): no control block, no refcount
inline std::shared_ptr<HeapObject> borrowRef(HeapObject *p) { return std::shared_ptr<HeapObject>(std::shared_ptr<void>(), p); }
struct ClassObject : HeapObject {
	string name;
	vector<Value> parents;
	vector<ClassObject *> mro;
	unordered_map<string, Value> staticFields;
	vector<string> staticOrder; // static field names in declaration order (Enum members)
	unordered_map<std::string, AccessLevel> fieldAccess;
	vector<string> fieldOrder; // instance fields in declaration order (the first `let self.x` of this class): what reflection lists
	unordered_map<std::string, uint8_t> fieldFlags; // per declared field: 1 const, 2 locked to its type
	unordered_map<std::string, std::shared_ptr<TypeSpec>> fieldSpecs; // declared union / collection types: whole-field writes must fit them
	struct MethodInfo {
		Value func;
		AccessLevel access;
	};
	unordered_map<string, MethodInfo> methods;
	// the nearest __construct__ up the MRO, valid while ctorEpoch == g_classEpoch (asked for every new object). Only VM code calls it, under the bridge lock in a native program.
	MethodInfo *ctor = nullptr;
	ClassObject *ctorOwner = nullptr;
	uint64_t ctorEpoch = 0;
	bool hasFieldInit = false;      // methods["__fields__"]: the body-level `let self.x` of a class without a constructor
	bool inheritsFieldInit = false; // an ancestor has one
	bool isErrorClass = false;      // Error or a class inheriting it: instances start with message and code
	// lazy answers of hasCopyHook / hasDestructor: -1 unknown, 0/1 known. Written by a read (the first binding, the first instance), so they are relaxed atomics
	// that are stored once with the final answer (never an intermediate one): safe when several workers ask at the same time (docs/concurrency.md, "Read paths")
	std::atomic<int8_t> copyState{-1};
	bool hasCopyHook() {
		int8_t st = copyState.load(std::memory_order_relaxed);
		if (st < 0) {
			st = 0;
			for (auto *c : mro)
				if (c->methods.count("__copy__"))
					st = 1;
			copyState.store(st, std::memory_order_relaxed);
		}
		return st == 1;
	}
	std::atomic<int8_t> destructState{-1};
	bool hasDestructor() {
		int8_t st = destructState.load(std::memory_order_relaxed);
		if (st < 0) {
			st = 0;
			for (auto *c : mro)
				if (c->methods.count("__destruct__"))
					st = 1;
			destructState.store(st, std::memory_order_relaxed);
		}
		return st == 1;
	}
	ClassObject(const string &n) : HeapObject(ValueType::CLASS), name(n) {
		mro.push_back(this);
	}
	MethodInfo *findCtor() {
		const uint64_t now = g_classEpoch;
		if (ctorEpoch != now) {
			ctor = nullptr;
			ctorOwner = nullptr;
			for (auto *c : mro) {
				auto it = c->methods.find("__construct__");
				if (it != c->methods.end()) {
					ctor = &it->second;
					ctorOwner = c;
					break;
				}
			}
			ctorEpoch = now;
		}
		return ctor;
	}
	bool computeMRO(); // false: the parents' orders contradict each other (mro is left as just this class)
	string toString() const { return "<class '" + name + "'>"; }
	void breakCycles() override {
		auto a_ = std::move(parents);
		auto b_ = std::move(staticFields);
		auto c_ = std::move(methods);
		mro.clear();
		g_classEpoch++;
	}
};
struct InstanceObject;
void destroyInstance(InstanceObject *inst); // what ~InstanceObject does before the members go
void registerDestructible(InstanceObject *inst); // src/vm_ops.cpp: instances of classes with __destruct__ are tracked for the exit pass
struct InstanceObject : HeapObject, std::enable_shared_from_this<InstanceObject> {
	ClassObject *klass;
	std::shared_ptr<HeapObject> klassHold; // keeps a class alive that was defined in a function that has returned
	unordered_map<string, Value> fields;
	unsigned long long dseq = 0; // creation order of an object with a __destruct__ (registerDestructible): fields and survivors are destroyed newest first
	bool needsDestruct = false; // klass has __destruct__ and it has not run yet (a class without one pays one byte)
	bool destructed = false;
	bool deleted = false; // `delete obj`: the references to its fields (PropRefObject) are dead
	std::unique_ptr<unordered_map<string, unsigned>> fieldDel; // `delete o.f` count per field; references made before it are dead
	unsigned fieldGen(const string &n) const {
		if (!fieldDel) return 0;
		auto it = fieldDel->find(n);
		return it == fieldDel->end() ? 0 : it->second;
	}
	InstanceObject(ClassObject *k, bool track = true) : HeapObject(ValueType::INSTANCE), klass(k) {
		if (track && k->hasDestructor()) {
			needsDestruct = true;
			registerDestructible(this);
		}
	}
	~InstanceObject() override; // runs __destruct__ on a copy of the fields (src/vm_ops.cpp)
	void breakCycles() override { auto t_ = std::move(fields); }
	string toString() const { return "<instance of '" + klass->name + "'>"; }
};
// A `weak` field (`let weak self.parent: Node | None`) holds a WeakCell as the `ref` of a value of type NONE: a reader that does not know about weak slots sees None (never a dangling
// object). `weakResolve` turns the slot into the object, or None once the last strong handle is gone (the std::weak_ptr expired: that is before the destructor of the object runs).
struct WeakCell : HeapObject {
	std::weak_ptr<InstanceObject> target;
	WeakCell() : HeapObject(ValueType::NONE) {}
};
Value weakValue(const std::shared_ptr<HeapObject> &instance); // the slot value for a store into a weak field
Value weakResolveSlow(const Value &slot);
inline Value weakResolve(const Value &slot) { return slot.type == ValueType::NONE && slot.ref ? weakResolveSlow(slot) : slot; }
// the fields of an instance in declaration order: base classes first, each in the order it declared them; a field no class declared (an error's message / code) goes last, by name
std::vector<std::pair<string, Value>> orderedFields(const InstanceObject *inst);
struct DeclaredRefObject;
struct RefObject : HeapObject {
	bool checks = true;						 // does checkStore do anything? (every store through a reference asks: no virtual call, no source position)
	ValueType fits = ValueType::NOTYPE; // a value of this scalar type always passes checkStore
	RefObject() : HeapObject(ValueType::REFERENCE) {}
	bool takes(const Value &v) const { return !checks || (fits != ValueType::NOTYPE && v.type == fits); }
	virtual Value *get_ptr() = 0;
	virtual DeclaredRefObject *asDeclared() { return nullptr; } // a reference to a variable (runs for every `f(@a)`: no dynamic_cast)
	virtual void checkStore(const Value &, int, int) {} // typed container element: reject a wrong value (src/vm_ops.cpp)
};
// what a reference points at once its target is gone: reads give NoType, writes are dropped
Value *deadRefTarget();
// A reference to an element does not own the container (ruling 4, 2026-12-14): once the list is replaced, cleared or freed the element is gone
// and the reference is dead (ReferenceError), like a dangling reference in C++ made safe.
struct ListRefObject : RefObject {
	std::weak_ptr<ListObject> list;
	int index;
	unsigned gen;
#ifdef YLANG_HOST_TABLE
	ListRefObject(std::shared_ptr<ListObject> l, int i) = delete; // the VM makes references; a library gets them as arguments and reads them through get_ptr (its vtable is in ymm)
#else
	ListRefObject(std::shared_ptr<ListObject> l, int i)
		 : list(l), index(i), gen(l->elements.gen) {}
#endif
	Value *get_ptr() override {
		auto l = list.lock();
		if (!l || l->elements.gen != gen || index < 0 || index >= (int)l->elements.size())
			return deadRefTarget(); // the element was removed (or the list shrank or died since: never revive)
		return &l->elements[index];
	}
	void checkStore(const Value &v, int l, int c) override;
	void breakCycles() override { list.reset(); }
};
// a reference to a variable; `let a: int`, `f(@a)`: what is stored through it must fit the declared type
struct DeclaredRefObject : RefObject {
	DeclaredRefObject() { checks = false; } // until declareRef
	std::shared_ptr<TypeSpec> declared;
	std::shared_ptr<HeapObject> owner; // the variable's name for the message (a StringObject: every `f(@a)` makes one of these, so it stays small)
	DeclaredRefObject *asDeclared() override { return this; }
	void checkStore(const Value &v, int l, int c) override;
};
// the reference on top was made just now from a variable of this declared type (one that is passed on belongs to somebody else)
void declareRef(const Value &ref, const std::shared_ptr<TypeSpec> &spec, const Value &owner);
// which variable each VM stack slot holds, so a reference to a local can tell it died
struct StackRefObject;
struct StackLife {
	std::vector<Value> *stack;
	std::vector<uint64_t> gen; // per slot; 0 = no live reference was taken to the variable there
	uint64_t next = 0;
	bool any = false; // no reference to a local taken yet: nothing to clear
	explicit StackLife(std::vector<Value> *s) : stack(s) {}
	std::vector<std::vector<std::weak_ptr<StackRefObject>>> closers; // per slot: the references a closure (`<<@a>>`) holds to the variable there
	void kill(size_t from) { // the variables in slots >= from are going away
		if (any)
			for (size_t i = from; i < gen.size() && i < stack->size(); i++) {
				if (i < closers.size() && !closers[i].empty())
					closeSlot(i);
				gen[i] = 0;
			}
	}
	void closeSlot(size_t i); // a closure outlives the variable: they share one heap cell from now on
};
struct StackRefObject : DeclaredRefObject { // @local
	std::weak_ptr<StackLife> life;
	size_t index;
	uint64_t gen;
	std::shared_ptr<Value> closed; // set when the variable died while a closure held this reference: the closure's own copy of the variable
	StackRefObject(const std::shared_ptr<StackLife> &l, size_t i, uint64_t g) : life(l), index(i), gen(g) {}
	Value *get_ptr() override {
		if (closed)
			return closed.get();
		auto l = life.lock();
		if (!l || index >= l->stack->size() || index >= l->gen.size() || l->gen[index] != gen)
			return deadRefTarget();
		return &(*l->stack)[index];
	}
};
inline void StackLife::closeSlot(size_t i) {
	auto cell = std::make_shared<Value>((*stack)[i]);
	for (auto &w : closers[i])
		if (auto r = w.lock())
			if (r->gen == gen[i] && !r->closed)
				r->closed = cell;
	closers[i].clear();
}
struct VectorRefObject : RefObject { // @v[i]
	std::weak_ptr<HeapObject> vec;
	int index;
	unsigned gen;
#ifdef YLANG_HOST_TABLE
	VectorRefObject(std::shared_ptr<HeapObject> v, int i) = delete; // the VM makes references; a library gets them as arguments and reads them through get_ptr (its vtable is in ymm)
#else
	VectorRefObject(std::shared_ptr<HeapObject> v, int i)
		 : vec(v), index(i), gen(v && v->type == ValueType::VECTOR ? static_cast<VectorObject *>(v.get())->gen : 0) {}
#endif
	Value *get_ptr() override;
	void breakCycles() override { vec.reset(); }
};
struct VarRefObject : DeclaredRefObject {
	std::shared_ptr<Env> env;
	std::string name;
	unsigned gen = 0; // Var::delGen when the reference was made
	VarRefObject(std::shared_ptr<Env> e, const std::string &n);
	Value *get_ptr() override;
	void breakCycles() override { auto t_ = std::move(env); }
};
struct PropRefObject : RefObject {
	std::shared_ptr<InstanceObject> inst;
	std::string name;
	unsigned gen;
#ifdef YLANG_HOST_TABLE
	PropRefObject(std::shared_ptr<InstanceObject> i, const std::string &n) = delete; // the VM makes references; a library gets them as arguments and reads them through get_ptr (its vtable is in ymm)
#else
	PropRefObject(std::shared_ptr<InstanceObject> i, const std::string &n)
		 : inst(i), name(n), gen(i->fieldGen(n)) {}
#endif
	Value *get_ptr() override {
		if (!inst || inst->deleted || inst->fieldGen(name) != gen)
			return deadRefTarget();
		return &inst->fields[name];
	}
	void checkStore(const Value &v, int l, int c) override;
	const std::shared_ptr<TypeSpec> *declaredSpec() const; // of the field; nullptr: none
	void breakCycles() override { auto t_ = std::move(inst); }
};
struct DictRefObject : RefObject {
	std::weak_ptr<DictObject> dict;
	Value key;
	unsigned gen;
#ifdef YLANG_HOST_TABLE
	DictRefObject(std::shared_ptr<DictObject> d, const Value &k) = delete; // the VM makes references; a library gets them as arguments and reads them through get_ptr (its vtable is in ymm)
#else
	DictRefObject(std::shared_ptr<DictObject> d, const Value &k)
		 : dict(d), key(k), gen(d ? d->gen : 0) {}
#endif
	Value *get_ptr() override {
		auto d = dict.lock();
		if (!d || d->gen != gen)
			return deadRefTarget();
		auto it = d->items.find(key);
		return it == d->items.end() ? deadRefTarget() : &it->second; // never re-create a removed key
	}
	void checkStore(const Value &v, int l, int c) override;
	void breakCycles() override { dict.reset(); }
};
struct SuperObject : HeapObject {
	Value instance;
	ClassObject *startClass;
	ClassObject *objClass; // the real class of the object (or the class the method was called on): what `obj` is in the parent's method
	SuperObject(Value inst, ClassObject *start, ClassObject *real = nullptr)
		 : HeapObject(ValueType::SUPER), instance(inst), startClass(start), objClass(real) {}
	string toString() const { return "<super: " + startClass->name + ">"; }
};
inline Value Value::Reference(Value *p, std::shared_ptr<HeapObject> owner) {
	Value v;
	v.type = ValueType::REFERENCE;
	v.ptr = p;
	v.ref = std::move(owner);
	return v;
}
inline Value Value::Int(long long v, bool /*locked*/, bool isConst) {
	Value x;
	x.type = ValueType::INT;
	x.iVal = v;
	x.isConst = isConst;
	return x;
}
inline Value Value::pInt(void *v, bool /*locked*/, bool isConst) {
	Value x;
	x.type = ValueType::INT;
	x.adress = v;
	x.isAddress = true;
	x.isConst = isConst;
	return x;
}
inline Value Value::BigInt(long long n) {
	Value v;
	v.type = ValueType::BIGINT;
	v.ref = std::make_shared<BigIntObject>(n);
	return v;
}
inline Value Value::BigInt(std::vector<uint32_t> chunks, bool isNegative) {
	Value v;
	v.type = ValueType::BIGINT;
	v.ref = std::make_shared<BigIntObject>(chunks, isNegative);
	return v;
}
// the result of BigInt arithmetic: a value that fits 64 bits is a plain int again (so `big - big` can go into an int() variable)
inline Value Value::BigInt(std::shared_ptr<BigIntObject> obj) {
	if (obj->chunks.size() <= 2) {
		uint64_t mag = obj->chunks[0] | (obj->chunks.size() > 1 ? (uint64_t)obj->chunks[1] << 32 : 0);
		if (!obj->isNegative && mag <= (uint64_t)INT64_MAX)
			return Value::Int((long long)mag);
		if (obj->isNegative && mag <= (uint64_t)INT64_MAX + 1)
			return Value::Int((long long)(0 - mag));
	}
	Value v;
	v.type = ValueType::BIGINT;
	v.ref = obj;
	return v;
}

inline Value Value::Float(double v, bool /*locked*/, bool isConst) {
	Value x;
	x.type = ValueType::FLOAT;
	x.fVal = v;
	x.isConst = isConst;
	return x;
}
inline Value Value::Bool(bool v, bool /*locked*/, bool isConst) {
	Value x;
	x.type = ValueType::BOOL;
	x.bVal = v;
	x.isConst = isConst;
	return x;
}
inline Value Value::String(const string &v, bool locked, bool /*isConst*/) {
	Value x;
	x.type = ValueType::STRING;
	x.ref = std::make_shared<StringObject>(v, locked);
	return x;
}
inline Value Value::String(string &&v) {
	Value x;
	x.type = ValueType::STRING;
	x.ref = std::make_shared<StringObject>(std::move(v));
	return x;
}
inline Value Value::None() {
	Value x;
	x.type = ValueType::NONE;
	return x;
}
inline Value Value::NoType() {
	Value x;
	x.type = ValueType::NOTYPE;
	return x;
}
inline Value Value::List() {
	Value x;
	x.type = ValueType::LIST;
	x.ref = std::make_shared<ListObject>();
	return x;
}
inline Value Value::List(const std::vector<Value> &elems, bool locked, bool /*isConst*/) {
	Value x;
	x.type = ValueType::LIST;
	x.ref = std::make_shared<ListObject>(elems, locked);
	return x;
}
uint8_t bytesElemOf(const Value &v); // an int 0..255 or an integer fixed-width that fits; OverflowError / TypeError (line 0) otherwise (methods_bytes.cpp)
std::vector<uint8_t> bytesFromIterable(const Value &src); // list, tuple, set, range, vector or bytes of byte values, checked as a whole
bool bytesHas(const Value &b, const Value &x); // `x in b`: a byte value, or a bytes as a sub-sequence
inline std::vector<uint8_t> &bytesOf(const Value &v) { return static_cast<BytesObject *>(v.ref.get())->data; }
inline Value Value::Bytes(std::vector<uint8_t> data) {
	Value x;
	x.type = ValueType::BYTES;
	x.ref = std::make_shared<BytesObject>(std::move(data));
	return x;
}
inline Value Value::Set() {
	Value x;
	x.type = ValueType::SET;
	x.ref = std::make_shared<SetObject>();
	return x;
}
inline Value Value::Set(const ValueSet &elems, bool locked) {
	Value x;
	x.type = ValueType::SET;
	x.ref = std::make_shared<SetObject>(elems, locked);
	return x;
}
inline Value Value::Tuple(const std::vector<Value> &elems, bool locked) {
	Value x;
	x.type = ValueType::TUPLE;
	std::vector<Value> constElems = elems;
	for (auto &e : constElems)
		e.isConst = true;
	x.ref = std::make_shared<TupleObject>(constElems, locked);
	return x;
}
inline Value Value::Dict(const ValueMap &m, bool locked) {
	Value x;
	x.type = ValueType::DICT;
	x.ref = std::make_shared<DictObject>(m, locked);
	return x;
}
inline Value Value::Paired(const std::vector<std::pair<Value, Value>> &p) {
	Value x;
	x.type = ValueType::PAIRED;
	x.ref = std::make_shared<PairedObject>(p);
	return x;
}
inline bool isKwPack(const Value &v) { return v.type == ValueType::PAIRED && !static_cast<PairedObject *>(v.ref.get())->plain; }
inline Value Value::Native(NativeFunc f) {
	Value x;
	x.type = ValueType::NATIVE_FUNCTION;
	x.ref = std::make_shared<NativeFunctionObject>(f);
	return x;
}
inline Value Value::Overload(const Value &first) {
	Value x;
	x.type = ValueType::OVERLOAD;
	x.ref = std::make_shared<OverloadObject>(first);
	return x;
}
inline Value Value::Omit() {
	Value v;
	v.type = ValueType::OMIT_MARKER;
	return v;
}
inline Value Value::File(const string &path) {
	Value x;
	x.type = ValueType::FILE;
	x.ref = std::make_shared<FileObject>(path);
	return x;
}

inline Value Value::Slice(Value s, Value e, Value p) {
	Value x;
	x.type = ValueType::SLICE;
	x.ref = std::make_shared<SliceObject>(s, e, p);
	return x;
}
void normalizeVectorElements(std::vector<Value> &elems); // src/objects.cpp: ruling 11 (2026-12-14)
inline Value Value::Vector(const std::vector<Value> &elems) {
	Value x;
	x.type = ValueType::VECTOR;
	auto vo = std::make_shared<VectorObject>(elems);
	normalizeVectorElements(vo->elements);
	x.ref = vo;
	return x;
}
inline Value Value::Error(std::shared_ptr<ErrorObject> e) {
	Value v;
	v.type = ValueType::ERROR;
	v.ref = e;
#ifdef VM_DEBUG_MODE
	v.__DEBUGGING__NAME__ = e->errType;
#endif
	return v;
}
inline Value Value::Class(const string &name) {
	Value v;
#ifdef VM_DEBUG_MODE
	v.__DEBUGGING__NAME__ = name;
#endif
	v.type = ValueType::CLASS;
	v.ref = make_shared<ClassObject>(name);
	return v;
}


inline long long Value::asInt() const {
	if (type == ValueType::INT)
		return iVal;
	if (type == ValueType::FLOAT) // a C++ cast of a float outside the int64 range (or nan) is undefined: saturate, like a BigInt below
		return fVal >= 9223372036854775808.0 ? LLONG_MAX : fVal < -9223372036854775808.0 ? LLONG_MIN : fVal != fVal ? 0 : (long long)fVal;
	if (type == ValueType::BOOL)
		return bVal ? 1 : 0;
	if (type == ValueType::BIGINT) // saturate: a BigInt never fits, so an index with it is out of range
		return static_cast<BigIntObject *>(ref.get())->isNegative ? LLONG_MIN : LLONG_MAX;
	if (type == ValueType::FIXED) { // kinds 1-4 signed, 5-8 unsigned, 9-10 float (fixed.hpp)
		int k = fw & 0x0F;
		if (k >= 9)
			return Value::Float(fVal).asInt();
		return k == 8 && iVal < 0 ? LLONG_MAX : iVal;
	}
	return 0;
}
inline void *Value::aspInt() const { return adress; }
inline double Value::asFloat() const {
	if (type == ValueType::FLOAT)
		return fVal;
	if (type == ValueType::INT)
		return (double)iVal;
	if (type == ValueType::BOOL)
		return bVal ? 1.0 : 0.0;
	if (type == ValueType::BIGINT)
		return static_cast<BigIntObject *>(ref.get())->toDouble();
	if (type == ValueType::FIXED) {
		int k = fw & 0x0F;
		return k >= 9 ? fVal : k == 8 ? (double)(unsigned long long)iVal : (double)iVal;
	}
	return 0.0;
}
inline bool Value::asBool() const {
	if (type == ValueType::BOOL)
		return bVal;
	if (type == ValueType::INT)
		return iVal != 0;
	if (type == ValueType::FLOAT)
		return fVal != 0.0;
	return isTruthy();
}
inline const string &Value::asString() const {
	static string empty;
	if (type == ValueType::STRING)
		return static_cast<StringObject *>(ref.get())->value;
	return empty;
}
inline bool Value::isNumber() const {
	return type == ValueType::INT || type == ValueType::FLOAT ||
			 type == ValueType::BIGINT;
}

inline bool Value::looseEquals(const Value &other) const {
	return isTruthy() == other.isTruthy();
}
inline Value Value::FromExisting(std::shared_ptr<HeapObject> existingRef, ValueType type) {
	Value v;
	v.type = type;
	v.ref = std::move(existingRef);
	return v;
}

inline bool ValueEqual::operator()(const Value &a, const Value &b) const {
	return a.strictEquals(b);
}
struct VectorHash {
	std::size_t operator()(const std::vector<Value> &vec) const {
		std::size_t seed = vec.size();
		ValueHash hasher;
		for (const auto &v : vec)
			seed ^= hasher(v) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
		return seed;
	}
};
struct VectorEqual {
	bool operator()(const std::vector<Value> &a,
		const std::vector<Value> &b) const {
		if (a.size() != b.size())
			return false;
		for (size_t i = 0; i < a.size(); ++i)
			if (!(a[i].strictEquals(b[i])))
				return false;
		return true;
	}
};
inline void setAdd(ValueSet &elems, const Value &v);
// how an object turns into text (its __display__, else __to_string__): installed by the Interpreter, which can run user code
extern std::function<bool(const Value &, std::string &)> instanceTextHook;
extern std::function<bool(const Value &, std::string &)> instanceInspectHook; // __inspect__, for repr()
// `$x` / `$param`: while g_cloneDunders is set, deepCopy hands every object that has a __clone__ to the hook (installed by the VM) and uses its result
YLANG_EXTERN_SHARED_PER_THREAD(YLANG_VM_TLS bool, g_cloneDunders);
// task transfer (src/conc.cpp): while set, deepCopy hands an object whose class has __copy__ to this hook (the hook runs __copy__ once, in the sender)
YLANG_EXTERN_SHARED_PER_THREAD(YLANG_VM_TLS bool, g_transferCopy);
extern bool (*transferHook)(const Value &, Value &); // objects and functions: a sync object is shared, a closure is cloned with transferred captures, __copy__ runs; true: out is the result
extern bool (*instanceCloneHook)(const Value &, Value &); // a plain pointer: constant-initialised, so a static initialiser elsewhere can set it
struct CloneDunderScope {
	bool saved = g_cloneDunders;
	CloneDunderScope() { g_cloneDunders = true; }
	~CloneDunderScope() { g_cloneDunders = saved; }
};
// `list * n` (2026-12-17): the n copies of a list share its class instances (deepCopy leaves an instance as it is while this is set), as native code does
YLANG_EXTERN_SHARED_PER_THREAD(YLANG_VM_TLS bool, g_shareInstances);
struct ShareInstancesScope {
	bool saved = g_shareInstances;
	ShareInstancesScope() { g_shareInstances = true; }
	~ShareInstancesScope() { g_shareInstances = saved; }
};
bool isSharedMutable(const Value &e); // a copy of a const collection marks such an element const
Value shallowCopy(const Value &val);
inline bool isModuleValue(const Value &v) { return v.type == ValueType::DICT && v.ref && static_cast<DictObject *>(v.ref.get())->isModule; } // `import "f.ymm"`: a const parameter takes it as it is
Value deepCopy(const Value &val);
Value applyCopy(const Value &v, CopyMode mode);
Value defaultOf(ValueType t);
inline int getGlobalVarId(const std::string &name) {
	static std::unordered_map<std::string, int> pool;
	static int nextId = 0;
	if (pool.find(name) == pool.end())
		pool[name] = nextId++;
	return pool[name];
}
struct Var {
	Value value;
	Value *alias = nullptr;
	bool isConst = false;
	bool isLocked = false;
	unsigned delGen = 0; // bumped by `delete x`: references made before it (VarRefObject) are dead
	unsigned seq = 0; // the how manieth variable of its Env this is: a scope lets go of them last first
};
// bumped whenever any Env gains, loses or clears names: a cached Var* stays valid while it is unchanged
// the Env destructor bumps it too, and a native program frees a library value on any worker: a counter that is a relaxed atomic (a plain mov / add when only one thread runs: g_vmMt false)
YLANG_SHARED(bool, g_vmMt, = false); // set by the native task runtime before it starts a second thread
struct ShapeCtr {
	std::atomic<uint64_t> v{1};
	operator uint64_t() const { return v.load(std::memory_order_relaxed); }
	void operator++() {
		if (__builtin_expect(g_vmMt, 0)) v.fetch_add(1, std::memory_order_relaxed);
		else v.store(v.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
	}
};
YLANG_SHARED(ShapeCtr, g_envShape, );
struct VarMap : unordered_map<string, Var> {
	using Base = unordered_map<string, Var>;
	using Base::Base;
	std::shared_ptr<std::vector<string>> order; // set for a module's globals only: names in definition order (an unordered_map's order differs per standard library)
	Var &operator[](const string &k) {
		size_t n = size();
		Var &r = Base::operator[](k);
		if (size() != n) {
			++g_envShape;
			if (order)
				order->push_back(k);
		}
		return r;
	}
	std::vector<string> orderedNames() const { // definition order when tracked, else every name
		std::vector<string> out;
		if (order) {
			for (auto &n : *order)
				if (find(n) != end() && std::find(out.begin(), out.end(), n) == out.end())
					out.push_back(n);
		} else
			for (auto &kv : *this)
				out.push_back(kv.first);
		return out;
	}
	size_t erase(const string &k) {
		++g_envShape;
		return Base::erase(k);
	}
	iterator erase(const_iterator it) {
		++g_envShape;
		return Base::erase(it);
	}
	void clear() {
		++g_envShape;
		Base::clear();
	}
	template <class... A>
	auto emplace(A &&...a) {
		++g_envShape;
		return Base::emplace(std::forward<A>(a)...);
	}
	template <class... A>
	auto insert(A &&...a) {
		++g_envShape;
		return Base::insert(std::forward<A>(a)...);
	}
};
struct Env {
	VarMap vars;
	~Env() { ++g_envShape; }
	std::shared_ptr<Env> parent = nullptr;
	void clear() {
		vars.clear();
	}
	Var &lookup(const string &n) {
		auto it = vars.find(n);
		if (it != vars.end())
			return it->second;
		if (parent)
			return parent->lookup(n);
		static Var nullVar;
		return nullVar;
	}
	bool existsLocal(const string &n) { return vars.find(n) != vars.end(); }
	void set(const string &n, Value v, bool locked, bool isConstVar = false);
	void declare(const string &n, Value v, bool locked, bool isConstVar); // a `let`: one that repeats a name replaces the first, whatever that one was
	Value get(const string &n);
	unsigned seqOf(const string &n) { auto it = vars.find(n); return it != vars.end() ? it->second.seq : (unsigned)vars.size() + 1; }
	void setAlias(const string &n, Value *target, bool locked = false, bool isConstVar = false) {
		Var v;
		v.alias = target;
		v.isConst = isConstVar;
		v.isLocked = locked;
		v.seq = seqOf(n);
		vars[n] = std::move(v);
	}
	void assign(const string &n, Value v);
	bool exists(const string &n) {
		if (vars.count(n))
			return true;
		if (parent)
			return parent->exists(n); // <--- Recursively check parent
		return false;
	}
};

inline VarRefObject::VarRefObject(std::shared_ptr<Env> e, const std::string &n) : env(e), name(n) {
	if (env && env->exists(name))
		gen = env->lookup(name).delGen;
}
inline Value *VarRefObject::get_ptr() {
	if (!env || !env->exists(name))
		return deadRefTarget(); // deleted; lookup would hand back a shared dummy
	auto &var = env->lookup(name);
	if (var.delGen != gen)
		return deadRefTarget(); // `delete name` ran since: the name may hold a value again, this reference stays dead
	if (var.alias)
		return var.alias;
	if (var.value.type == ValueType::REFERENCE && var.value.get_ptr_safe())
		return var.value.get_ptr_safe();
	return &var.value;
}

[[noreturn]] void throwDeadReference(); // src/objects.cpp: ReferenceError
// the target of a reference without the liveness check: the garbage collector and `deadRefTarget()` comparisons use it
inline Value *Value::get_ptr_probe() const {
	if (ref && ref->type == ValueType::REFERENCE)
		return static_cast<RefObject *>(ref.get())->get_ptr();
	return type == ValueType::REFERENCE ? ptr : nullptr; // ptr shares bytes with the scalars
}
// the target of a reference; reading or writing a reference whose element, field, key or variable no longer exists is a ReferenceError (ruling 4, 2026-12-14)
inline Value *Value::get_ptr_safe() const {
	Value *p = get_ptr_probe();
	if (p && ref && ref->type == ValueType::REFERENCE && p == deadRefTarget())
		throwDeadReference();
	return p;
}
static inline uint32_t divMod1e9(std::vector<uint32_t> &chunks) {
	uint64_t remainder = 0;
	for (int i = (int)chunks.size() - 1; i >= 0; i--) {
		uint64_t combined = (remainder << 32) | chunks[i];
		chunks[i] = (uint32_t)(combined / 1000000000ULL);
		remainder = combined % 1000000000ULL;
	}
	while (chunks.size() > 1 && chunks.back() == 0)
		chunks.pop_back();
	return (uint32_t)remainder;
}
std::string bigIntToString(BigIntObject *big);
// shortest text that reads back as the same double; whole numbers keep a ".0" (2.0 -> "2.0")
static inline std::string formatNumber(double val, bool f32 = false) { // f32: val is a float32 value, print the shortest text that reads back as that float
	if (std::isnan(val))
		return "nan";
	if (std::isinf(val))
		return val < 0 ? "-inf" : "inf";
#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
	{ // fast path: the shortest text that reads back as val, from std::to_chars (no snprintf/strtod round trips); same text as the loop below gives
		char sb[40];
		auto r = f32 ? std::to_chars(sb, sb + sizeof sb, (float)val, std::chars_format::scientific) : std::to_chars(sb, sb + sizeof sb, val, std::chars_format::scientific);
		bool notPow2 = true; // at a power of two the interval below is narrower: the loop below may need one more digit, so it decides
		if (f32) {
			float fv = (float)val;
			uint32_t bits;
			std::memcpy(&bits, &fv, 4);
			notPow2 = (bits & 0x7FFFFFu) != 0;
		} else {
			uint64_t bits;
			std::memcpy(&bits, &val, 8);
			notPow2 = (bits & 0xFFFFFFFFFFFFFull) != 0;
		}
		if (r.ec == std::errc() && notPow2) {
			*r.ptr = '\0'; // to_chars does not terminate: atoi below reads the exponent
			const char *q = sb;
			bool neg = *q == '-';
			if (neg)
				q++;
			char dg[24];
			int nd = 0;
			for (; q < r.ptr && *q != 'e'; q++)
				if (*q >= '0' && *q <= '9' && nd < 20)
					dg[nd++] = *q;
			int e10 = 0;
			if (q < r.ptr && *q == 'e')
				e10 = std::atoi(q + 1);
			if (nd >= 1 && nd <= 17) {
				std::string out;
				out.reserve(32);
				if (neg)
					out += '-';
				if (e10 >= -5 && e10 < 16) {
					if (e10 >= 0) {
						if (nd <= e10 + 1) {
							out.append(dg, (size_t)nd);
							out.append((size_t)(e10 + 1 - nd), '0');
							out += ".0";
						} else {
							out.append(dg, (size_t)e10 + 1);
							out += '.';
							out.append(dg + e10 + 1, (size_t)(nd - e10 - 1));
						}
					} else {
						out += "0.";
						out.append((size_t)(-e10 - 1), '0');
						out.append(dg, (size_t)nd);
					}
				} else {
					out += dg[0];
					if (nd > 1) {
						out += '.';
						out.append(dg + 1, (size_t)nd - 1);
					}
					out += 'e';
					out += e10 < 0 ? '-' : '+';
					int ae = e10 < 0 ? -e10 : e10;
					if (ae < 10)
						out += '0';
					out += std::to_string(ae);
				}
				return out;
			}
		}
	}
#endif
	char buf[40];
	int prec = 1;
#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
	{ // the shortest text that reads back as val has this many digits, so no shorter precision can pass the test below:
	  // start the search there (same result as starting at 1, one snprintf instead of up to 16)
		char sb[40];
		auto r = f32 ? std::to_chars(sb, sb + sizeof sb, (float)val, std::chars_format::scientific) : std::to_chars(sb, sb + sizeof sb, val, std::chars_format::scientific);
		if (r.ec == std::errc()) {
			int digits = 0;
			for (const char *q = sb; q < r.ptr && *q != 'e'; q++)
				digits += (*q >= '0' && *q <= '9');
			if (digits >= 1 && digits <= 17)
				prec = digits;
		}
	}
#endif
	for (; prec < 17; prec++) {
		snprintf(buf, sizeof buf, "%.*e", prec - 1, val);
		if (f32 ? strtof(buf, nullptr) == (float)val : strtod(buf, nullptr) == val)
			break;
	}
	snprintf(buf, sizeof buf, "%.*e", prec - 1, val);
	std::string t = buf;
	std::string sign = t[0] == '-' ? "-" : "";
	if (!sign.empty())
		t.erase(0, 1);
	size_t ep = t.find('e');
	int e10 = std::atoi(t.c_str() + ep + 1);
	std::string digits = t.substr(0, ep);
	digits.erase(std::remove(digits.begin(), digits.end(), '.'), digits.end());
	std::string out;
	if (e10 >= -5 && e10 < 16) {
		if (e10 >= 0) {
			if ((int)digits.size() <= e10 + 1)
				out = digits + std::string(e10 + 1 - digits.size(), '0') + ".0";
			else
				out = digits.substr(0, e10 + 1) + "." + digits.substr(e10 + 1);
		} else
			out = "0." + std::string(-e10 - 1, '0') + digits;
	} else {
		out = digits.substr(0, 1) + (digits.size() > 1 ? "." + digits.substr(1) : "") + "e" + (e10 < 0 ? "-" : "+");
		std::string ex = std::to_string(std::abs(e10));
		out += (ex.size() < 2 ? "0" : "") + ex;
	}
	return sign + out;
}
static inline std::string ptr_to_string(void *p) {
	std::ostringstream oss;
	oss << p;
	return oss.str();
}
std::string valueToString(const Value &v, int line = 0, int col = 0);
// every recursive walk over nested containers (print, string, copy, compare, sum) holds one of these: past MAX_NEST_DEPTH levels it raises RecursionError instead of overflowing the C stack
constexpr int MAX_NEST_DEPTH = 1000;
struct NestGuard {
	static int &depth() { return g_hot.nestDepth; }
	NestGuard() {
		if (++depth() > MAX_NEST_DEPTH) {
			--depth();
			throw RecursionError("Maximum nesting depth exceeded (1000 nested containers). Does a container hold itself, or is the nesting far too deep?", 0, 0);
		}
	}
	~NestGuard() { --depth(); }
};
static inline std::string PrintProperty(const Value &v) {
	if (v.isConst && v.isLocked)
		return "Locked Const ";
	else if (v.isConst)
		return "Const ";
	else if (v.isLocked)
		return "Locked ";
	else
		return "";
	return "failure";
}
std::string PrintStackForDebug(const std::vector<Value> &stack);
bool lessValue(const Value &a, const Value &b, const std::shared_ptr<Env> &globals, const std::function<Value(MethodCallExpr *)> &methodResolver, const std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> &importResolver);
struct CacheKeyCmp {
	bool operator()(const vector<Value> &a, const vector<Value> &b, std::shared_ptr<Env> globals, std::function<Value(MethodCallExpr *)> methodResolver, std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> importResolver) const {
		return std::lexicographical_compare(
			a.begin(), a.end(), b.begin(), b.end(),
			[&](const Value &x, const Value &y) { return lessValue(x, y, globals, methodResolver, importResolver); });
	}
};
struct Chunk;
// a module loaded from a .ymm file: its globals, and where its code came from (for diagnostics)
struct ModuleInfo {
	std::shared_ptr<Env> env;
	string file, absPath, source;
	Value exportVal; // the dict `import "f.ymm"` gives; built once so repeated imports share it
	std::set<string> privateNames; // top-level names under `#private:` (a `#module` file): the export dict and `import *` leave them out
};
YLANG_SHARED(std::shared_ptr<Env>, builtinEnv, ); // print, Error, ...: what every module's globals sit on top of
YLANG_SHARED(std::shared_ptr<ModuleInfo>, currentLoadingModule, ); // set while a module is being compiled
YLANG_SHARED(std::vector<std::shared_ptr<ModuleInfo>>, loadedModules, );
YLANG_SHARED(bool, anyModuleLoaded, = false); // false: no function can belong to a module, calls skip the globals switch
struct FunctionObject : HeapObject {
	std::string name;
	std::shared_ptr<ModuleInfo> module = currentLoadingModule; // null: part of the main program
	vector<ParamSpec> params;
	ValueType returnType;
	std::shared_ptr<TypeSpec> returnSpec; // `-> list()[int()]|...`
	vector<Expr *> defaultRetArgs;
	vector<Chunk *> defaultRetChunks;
	bool returnsConst;
	bool returnsRef = false;
	vector<Stmt *> body;
	std::shared_ptr<Env> closure;
	bool isCached;
	int8_t isCtor = -1; // -1 unknown; set by OP_RETURN: the function is a __construct__
	int8_t plainCall = -1; // -1 unknown, 1: no variadic/kwargs/`$` parameter (OP_CALL binds positionally), 2: the same with a class, union or collection type (paramFits)
	ClassObject *owner = nullptr;
	bool usesSelf = false; // a method whose body names `self`: calling it on the class (no instance) is an error
	bool keepArgFlags = false; // the binder leaves every argument as it is, flags kept and containers not copied (the native backend's operator stubs hand their operands through)
	int captureSlots = 0; // closure template: locals after the parameters that a call fills with `captured`
	std::shared_ptr<HeapObject> origin; // a closure's copy shares the chunks of the function it was made from and keeps it alive
	vector<Value> captured; // closure: values taken when the function value was made; every call pushes them into the slots after the parameters
	Chunk *chunk;
	std::unordered_map<vector<Value>, Value, VectorHash, VectorEqual> cache;
	ValueMap singleArgCache;
	FunctionObject(const vector<ParamSpec> &p, ValueType rt, vector<Expr *> dra,
		bool rc, const vector<Stmt *> &b, std::shared_ptr<Env> c,
		bool cached, Chunk *ch = nullptr, bool rr = false)
		 : HeapObject(ValueType::FUNCTION),
			params(p),
			returnType(rt),
			defaultRetArgs(dra),
			returnsConst(rc),
			returnsRef(rr),
			body(b),
			closure(c),
			isCached(cached),
			chunk(ch) {}
	~FunctionObject() override;
	void breakCycles() override {
		auto a_ = std::move(closure);
		auto b_ = std::move(cache);
		auto c_ = std::move(singleArgCache);
		auto d_ = std::move(captured); // `f = lambda<<@f>>`: a circle of the closure and its cell
	}
};
// the element of s that is === v, or s.end()
inline ValueSet::const_iterator setFind(const ValueSet &s, const Value &v) {
	auto it = s.find(v);
	if (it == s.end() && v.ref && v.type != ValueType::STRING && v.type != ValueType::BIGINT) // an object changed since it was added sits under its old hash; vectors are equal within a tolerance
		for (it = s.begin(); it != s.end() && !it->strictEquals(v); ++it) {}
	return it;
}
inline void setAdd(ValueSet &elems, const Value &v) {
	// 2026-12-19: a set holds the objects themselves (like a list); `s.add($o)` / `{$o}` copies. Mutating an element changes its hash: the set is then unreliable (Python's rule)
	ShareInstancesScope share_;
	Value finalVal = deepCopy(v);
	finalVal.isConst = true;
	elems.insert(finalVal);
}
// 2026-12-27 ruling: a dict owns its keys. A key that a variable (or a list) also holds is copied when it is inserted, so `k.upper()` cannot change it
// inside the dict (and break its hash). Only a new entry pays: an existing key stays, a temporary or a literal constant is stored as it is.
inline bool dictKeyShared(const Value &k) {
	if (k.type == ValueType::STRING)
		return k.ref && !static_cast<StringObject *>(k.ref.get())->literal && k.ref.use_count() > 1;
	if (k.type == ValueType::TUPLE) {
		for (const Value &e : static_cast<TupleObject *>(k.ref.get())->elements)
			if (e.type == ValueType::STRING || e.type == ValueType::TUPLE || e.type == ValueType::LIST || e.type == ValueType::BYTES || e.type == ValueType::SET)
				return true;
	}
	return false;
}
inline Value dictKeyOwn(const Value &k) {
	if (!dictKeyShared(k)) return k;
	if (k.type == ValueType::STRING) {
		Value c = Value::String(static_cast<StringObject *>(k.ref.get())->value);
		c.isConst = k.isConst;
		c.isLocked = k.isLocked;
		return c;
	}
	ShareInstancesScope share_;
	Value c = deepCopy(k);
	c.isConst = k.isConst;
	return c;
}
// a key that leaves the dict (`keys()`, `find_key()` ...): the caller gets its own string, so changing it cannot change the key
inline Value dictKeyOut(const Value &k) {
	if (k.type == ValueType::STRING && k.ref) // a literal too: it cannot be changed in place
		return Value::String(static_cast<StringObject *>(k.ref.get())->value);
	return k.type == ValueType::TUPLE ? dictKeyOwn(k) : k;
}
inline Value &dictSlot(ValueMap &m, const Value &k) {
	if (k.type == ValueType::STRING || k.type == ValueType::TUPLE)
		return m.slot(k, dictKeyShared, dictKeyOwn);
	return m[k];
}
void enableColors();
void printValue(const Value &v, std::unordered_set<const HeapObject *> &seen, bool quoteStrings, Inspector *inspect = nullptr);
void printValue(const Value &v);
struct ValueExpr : public Expr {
	Value val;
	Value *sourcePtr = nullptr;
	ValueExpr(Value v, Value *src = nullptr)
		 : Expr(ExprType::NUMBER), val(v), sourcePtr(src) {}
};
enum class Magic_Methods : uint8_t {

	/*
	================================================================
	1. LIFECYCLE & IDENTITY
	Distinct from Python's "init/del", using Constructor terminology
	================================================================
	*/
	__construct__, // (was __init__)   Called on creation
	__destruct__,	// (was __del__)    Called on cleanup
	__copy__,		// (was __scopy__)  Shallow copy
	__clone__,		// (was __dcopy__)  Deep copy
	__ref__,			// (was __rcopy__)  Reference copy
	__mro__,			// Method Resolution Order

	/*
	================================================================
			  2. REPRESENTATION & DEBUGGING
			  Focus on "Displaying" vs "Inspecting"
	================================================================
	*/
	__display__, // (was __show__)   User-friendly string representation
	__inspect__, // (was __debug__)  Programmer-focused raw representation

	/*
	================================================================
			  3. ARITHMETIC (VERBS OVER ABBREVIATIONS)
			  Using full words makes it feel less like C macros
	================================================================
	*/
	// Standard           // Reverse (Right-hand side)
	__plus__,
	__r_plus__, // (was __add__)
	__minus__,
	__r_minus__, // (was __sub__)
	__times__,
	__r_times__, // (was __mul__)
	__divide__,
	__r_divide__, // (was __div__)
	__int_divide__,
	__r_int_divide__, // (was __div__)
	__power__,
	__r_power__, // (was __pow__)
	__modulo__,
	__r_modulo__, // (was __mod__ - added this, usually needed)

	/*
	================================================================
			  3.5 inplace assignment for arithmetic operators
			  Using full words makes it feel less like C macros
	================================================================
	*/
	__plus_eq__,		 // (was __iadd__)    obj1 += obj2
	__minus_eq__,		 // (was __isub__)    obj1 -= obj2
	__times_eq__,		 // (was __imul__)    obj1 *= obj2
	__divide_eq__,		 // (was __idiv__)    obj1 /= obj2
	__int_divide_eq__, // (was __idiv__)    obj1 //= obj2
	__power_eq__,		 // (was __ipow__)    obj1 **= obj
	__modulo_eq__,		 // (was __imod__)    obj1 %= obj2

	/*
	================================================================
			  4. UNARY & STATE MODIFIERS
	================================================================
	*/
	__negative__,	// (was __neg__)    -x
	__increment__, // (was __inc__)    x++
	__decrement__, //                  x--
	__invert__,		// (was __not__)    ~x (Bitwise not)

	/*
	================================================================
			  5. LOGIC
			  Explicit naming to Boolean logic
	================================================================
	*/
	// Standard            // Reverse
	__xor__,
	__r_xor__, // (was __xor__)
	__nand__,
	__r_nand__, // (was __nand__)
	__nor__,
	__r_nor__, // (was __nor__)
	__nxor__,
	__r_nxor__, // (was __nxor__)

	__bit_and__, // `&&`  (the bitwise family; `&&=` etc. use the plain forms too)
	__r_bit_and__,
	__bit_or__, // `||`
	__r_bit_or__,
	__bit_xor__, // `^^`
	__r_bit_xor__,
	__bit_shl__, // `<<`
	__r_bit_shl__,
	__bit_shr__, // `>>`
	__r_bit_shr__,

	/*
	================================================================
			  6. COMPARISON (THE JUDGES)
			  Using "is" makes the intent readable
	================================================================
	*/
	__equals__,		 // (was __eq__)     ==
	__differs__,	 // (was __neq__)    !=
	__identical__,	 // (was __seq__)    === (Strict equality)
	__distinct__,	 // (was __sneq__)   !== (Strict inequality)
	__less__,		 // (was __lt__)     <
	__less_eq__,	 // (was __lte__)    <=
	__greater__,	 // (was __gt__)     >
	__greater_eq__, // (was __gte__)    >=

	/*
	================================================================
			  7. CONTAINER & ACCESS
			  Moving away from "getitem/setitem" to "at/put" style
	================================================================
	*/
	__count__,			// (was __len__)    Size of container
	__at__,				// (was __get__)    val = obj[key]
	__put__,				// (was __set__)    obj[key] = val
	__call__,			// () operator to call like a function
	__has__,				// (was __contains__) if x is in obj
	__lacks__,			// if x is not in obj

	/*
	================================================================
			  8. ITERATION (FLOW)
	================================================================
	*/
	__traverse__, // (was __iter__)   Returns the iterator object
	__advance__,  // (was __next__)   Moves to next item

	/*
	================================================================
			  9. CASTING (TRANSFORMATION)
			  "to" prefix implies conversion
	================================================================
	*/
	__to_int__,		// (was __int__)
	__to_float__,	// (was __float__)
	__to_string__, // (was __string__)
	__to_bool__,	// (was __bool__)
	__to_list__,	// (was __list__)
	__to_set__,		// (was __set__)
	__to_dict__,	// (was __dict__)
	__to_tuple__,	// (was __tuple__)
	__to_vector__, // (was __vector__)
	__to_range__,	// (was __range__)

	/*
	================================================================
			  10. INFO
	================================================================
	*/
	__var_count__,
	__var_names__,
	__var_values__,
	__var_pairs__,
	__var_reverse_pairs__,
	__function_count__,
	__function_names__,
	__all_count__,
	__all_names__,
};
std::string magic_methods_to_string(Magic_Methods Magic_method);

enum class OpCode : uint8_t {
	// Literals & Constants
	OP_CONSTANT,
	OP_CONSTANT_LONG,
	OP_TRUE,
	OP_FALSE,
	OP_NONE,
	OP_NOTYPE,
	// Variables & Scope
	OP_DEFINE_VAR,
	OP_GET_VAR,
	OP_SET_VAR,
	OP_DEEP_COPY,
	OP_REF_LOCAL,
	OP_DEFINE_REF,
	OP_REF_VAR,
	OP_REF_INDEX,
	OP_SET_REF,
	OP_SHALLOW_COPY,
	OP_MULTI_SET,
	OP_GET_LOCAL,
	OP_SET_LOCAL,
	OP_INC_LOCAL,
	OP_SET_FLAGS,
	OP_REF_PROPERTY,
	OP_DELETE,
	// Arithmetic & Logic
	OP_ADD,
	OP_SUB,
	OP_MUL,
	OP_DIV,
	OP_FAST_IADD,
	OP_FAST_ISUB,
	OP_FAST_IMUL,
	OP_FAST_IDIV,
	OP_FAST_FADD,
	OP_FAST_FSUB,
	OP_FAST_FMUL,
	OP_FAST_FDIV,
	OP_FAST_SADD,
	OP_CTLE_TICK,
	OP_FLOOR_DIV,
	OP_MOD,
	OP_POW,
	OP_IADD,
	OP_ISUB,
	OP_IMUL,
	OP_IDIV,
	OP_IFLOOR_DIV,
	OP_IMOD,
	OP_IPOW,
	OP_DUP,
	OP_DUP_2,
	OP_EQ,
	OP_NEQ,
	OP_LT,
	OP_GT,
	OP_LTE,
	OP_GTE,
	OP_COLON,
	OP_STRICT_NEQ,
	OP_NOT,
	OP_AND,
	OP_OR,
	OP_XOR,
	OP_IS,
	OP_IN,
	OP_IS_NOT,
	OP_STRICT_EQ,
	OP_IS_IN,
	OP_IS_NOT_IN,
	OP_NXOR,
	OP_NAND,
	OP_NOR,
	OP_NEGATE,
	OP_SHIELD_END, // slot: the cleanup is over, unless the local says that it was part of another one
	OP_DECREMENT,
	OP_BITWISE_AND,
	OP_BITWISE_OR,
	OP_BITWISE_XOR,
	OP_BITWISE_NOT,
	OP_BITWISE_SHL,
	OP_BITWISE_SHR,
	OP_PRE_INCREMENT,
	OP_PRE_DECREMENT,
	// Containers
	OP_BUILD_LIST,
	OP_BUILD_TUPLE,
	OP_BUILD_SET,
	OP_BUILD_DICT,
	OP_UNPACK_DICT,
	OP_BUILD_RANGE,
	OP_BUILD_VECTOR,
	OP_BUILD_FSTRING,
	OP_BUILD_FILE,
	OP_BUILD_SLICE,
	// OOP
	OP_CLASS,
	OP_METHOD,
	OP_GET_PROPERTY,
	OP_SET_PROPERTY,
	OP_INC_PROPERTY,
	OP_CLASS_FIELD,
	OP_SUPER,
	// Comprehension
	OP_LIST_APPEND,
	OP_SET_ADD,
	OP_DICT_SET,
	OP_LIST_TO_TUPLE,
	OP_LIST_TO_VECTOR,
	// Access & Calls
	OP_GET_INDEX,
	OP_SET_INDEX,
	OP_INC_INDEX,
	OP_INVOKE,
	OP_CALL,
	// Control Flow
	OP_JUMP,
	OP_JUMP_IF_FALSE,
	OP_LOOP,
	OP_RETURN,
	OP_TO_STREAM,
	OP_JUMP_IF_NOT_LT,
	OP_BREAK,
	OP_CONTINUE,
	OP_SKIP,
	OP_SHIELD_BEGIN, // in a program that spawns: a finally block or a handler of a cancellation starts (src/conc.cpp, shieldOn); pushes what OP_SHIELD_END needs
	OP_FOR_ITER,
	OP_SKIP_ITER,
	OP_SWITCH_TABLE,
	// Errors & Systems
	OP_THROW,
	OP_POP_CHECK, // POP, the last one of a scope in a program that spawns: a task of that scope that failed and was never joined raises its error here
	OP_IMPORT,
	OP_POP,
	OP_DEBUG_NAME,
	OP_REPL_PRINT,
	OP_TRY_ENTER,
	OP_TRY_EXIT,
	OP_CATCH,
	OP_RETHROW,
	OP_END_FINALLY,
	OP_CHECK_TYPE, // specIdx nameIdx: the value on top must fit chunk->typeSpecs[specIdx]
	OP_SET_LOCAL_POP, // slot: an assignment statement (SET_LOCAL + POP)
	OP_ARITH_LOCAL, // slot kind: local (+=|-=|*=) top, for a local whose type is fixed (:= or declared)
	OP_POP_JUMP_IF_FALSE, // hi lo: test, pop, jump (an if/while condition)
	OP_SPREAD_ARG, // kind: stack [list, v] -> [list]: 0 append v, 1 append every element of v (`*v`), 2 append the key/value pairs of dict v as keyword arguments (`**v`)
	OP_SPREAD_EXPAND, // kind (0: call, list below the callee; 1: invoke, list on top): pushes the list's elements and writes their number into the argument count of the CALL / INVOKE that follows
	OP_UNPACK_DICT_REF, // like UNPACK_DICT, but the values list holds a reference to each entry (`for k, @v in d`)
	OP_INCDEC, // inc: top = top + 1 (inc=1) or top - 1 (inc=0) the way `x++` / `x--` do on any value (objects: __increment__/__decrement__, __plus_eq__/__minus_eq__, __plus__/__minus__)
	OP_UNPACK_N, // n: pops a tuple or list of exactly n elements and pushes them in order (ValueError otherwise); `let a, b = f()`
	OP_JUMP_IF_NOT_OBJECT, // hi lo: jump unless the value on top (left on the stack) is an instance; `nand`/`nor` use it to keep short-circuiting plain values
	OP_BIND_ALIAS, // like SHALLOW_COPY, but a vector is shared (`let v2 := v1`: ruling 11 of 2026-12-14)
	OP_IS_IN_CONST, // hi lo neg: pops the item, tests it against the list / tuple / set constant constants[hi lo] (no copy of the constant), pushes the result (neg: `is not in`)
	OP_BUILD_LIST_CONST, // hi lo: pushes a new list whose elements are copies of the elements of the list constant constants[hi lo] (a literal of ints / floats / bools only)
	// ---- quickened instructions: never emitted, never stored in .ymc/.yb (the loaders reject them).
	// quickenChunk() overwrites only the first opcode byte of a recognised sequence when a chunk first runs; the rest of the
	// sequence stays in place, so jumps into it, instruction lengths and the line/column table are untouched. Each handler reads the
	// operands of the original sequence, takes its int/float fast path, or re-dispatches the original first opcode (Chunk::quickOrig).
	OP_Q_GET2,           // GET_LOCAL a, GET_LOCAL b
	OP_Q_LL_BIN,         // GET_LOCAL a, GET_LOCAL b, BIN                 (BIN: + - * % < <= > >= === !==)
	OP_Q_LK_BIN,         // GET_LOCAL a, CONSTANT k, BIN
	OP_Q_LL_CMPJ,        // GET_LOCAL a, GET_LOCAL b, CMP, POP_JUMP_IF_FALSE
	OP_Q_LK_CMPJ,        // GET_LOCAL a, CONSTANT k, CMP, POP_JUMP_IF_FALSE
	OP_Q_CMPJ,           // CMP, POP_JUMP_IF_FALSE
	OP_Q_BIN_SC_SLP,     // BIN, SHALLOW_COPY, SET_LOCAL_POP s            (BIN: + - *)
	OP_Q_BIN_SC_CT_SLP,  // BIN, SHALLOW_COPY, CHECK_TYPE, SET_LOCAL_POP s
	OP_Q_SC_SLP,         // SHALLOW_COPY, SET_LOCAL_POP s
	OP_Q_SC_CT_SLP,      // SHALLOW_COPY, CHECK_TYPE, SET_LOCAL_POP s
	OP_Q_POP_LOOP,       // POP, LOOP
	OP_Q_GETVAR_CALL,    // GET_VAR n, CALL argc
	// ---- stored opcodes added after the quickened block (numbered last so the numbers of the others did not move)
	OP_JUMP_SET_OR, // hi lo: `a | b`: the left value stays on the stack; a set goes on to evaluate b, any other value that is truthy jumps (it is the result), a falsy one goes on
	OP_JUMP_SET_AND, // hi lo: `a & b`: a set goes on, any other falsy value jumps (it is the result), a truthy one goes on
	OP_SET_OR, // [a, b] -> union when both are sets, else `a or b` (a when truthy, else b)
	OP_SET_AND, // [a, b] -> intersection when both are sets, else `a and b` (b when a is truthy, else a)
	OP_SET_XOR, // [a, b] -> symmetric difference when a is a set (b must be one: TypeError), else `a xor b`
	OP_WIDE, // hi, then an instruction: its name operand (a constant index) is hi*256 + the operand byte (more than 256 names in one function; format version 5 / 6)
	OP_UNPACK_STREAMS, // n: pops a list or tuple of n-element tuples / lists and pushes n lists, one per position (`for a, b, c in triples`)
	OP_POP_UNDER, // n: removes the n slots below the top value, newest first, and keeps the top (a `return` leaving a try block: its locals die before the finally code runs)
	OP_REF_INDEX_ARG // [base, index]: an argument written without `@` for an `@` parameter: a reference where OP_REF_INDEX makes one; a slice, a letter of a text, an element of a tuple or bytes: the value
};
std::string OpCodeToString(OpCode num);
struct Chunk {
	vector<uint8_t> code;
	vector<Value> constants;
	// OP_IS_IN_CONST on a list of more than 8 ints or strings: the values as a hash set, built the first time the instruction runs (kind 1: ints, 2: strings)
	struct ConstSet {
		int kind = 0;
		std::unordered_set<long long> ints;
		std::unordered_set<std::string> strs;
	};
	std::unordered_map<uint32_t, ConstSet> isInSets;
	vector<std::shared_ptr<TypeSpec>> typeSpecs; // operands of OP_CHECK_TYPE
	struct GlobalSlot {
		struct Var *var = nullptr;
		uint64_t shape = 0;
		struct Env *env = nullptr;
	};
	vector<GlobalSlot> globalCache; // OP_GET_VAR: the Var each name constant resolved to
	// OP_GET_PROPERTY / OP_SET_PROPERTY / OP_INVOKE: per name constant, what the last lookup decided for one
	// (class, calling class); valid only while epoch == g_classEpoch
	struct AttrSlot {
		ClassObject *cls = nullptr, *caller = nullptr;
		uint64_t epoch = 0;
		ClassObject *owner = nullptr;
		ClassObject::MethodInfo *method = nullptr;
		uint8_t flags = 0; // set: fieldFlagsOf
		bool hasSpec = false; // set: a declared collection/union type applies
		const uint8_t *site = nullptr; // decl: the instruction that has run
	};
	struct AttrCache {
		AttrSlot get, set, invoke, decl;
	};
	vector<AttrCache> attrCache;
	vector<std::string> captureNames; // a closure template: the names of its captures, in order (TransferError texts)
	vector<int> lines;
	vector<int> columns;
	bool quickened = false;
	vector<uint8_t> quickOrig; // per code offset: the opcode a quickened instruction replaced (empty: nothing quickened)
	void write(uint8_t byte, int line, int col) {
		code.push_back(byte);
		lines.push_back(line);
		columns.push_back(col);
	}
	void write(OpCode op, int line, int col) {
		write(static_cast<uint8_t>(op), line, col);
	}
	static void markLiteral(const Value &v) {
		if (v.type == ValueType::STRING && v.ref)
			static_cast<StringObject *>(v.ref.get())->literal = true;
	}
	// finding an equal constant is a hash lookup for scalars (a linear scan made compile time quadratic); everything else still scans
	std::unordered_multimap<size_t, int> scalarIndex;
	vector<int> otherIndex;
	size_t indexed = 0; // constants below this are in the index (chunks loaded from a file fill `constants` directly)
	static bool isScalarConst(const Value &v) {
		return v.type == ValueType::INT || v.type == ValueType::FLOAT || v.type == ValueType::STRING || v.type == ValueType::BOOL || v.type == ValueType::NONE;
	}
	static size_t scalarKey(const Value &v) { return ValueHash{}(v) * 31 + (size_t)v.type; }
	int addConstant(Value v) {
		for (; indexed < constants.size(); indexed++) {
			if (isScalarConst(constants[indexed]))
				scalarIndex.emplace(scalarKey(constants[indexed]), (int)indexed);
			else
				otherIndex.push_back((int)indexed);
		}
		bool scalar = isScalarConst(v);
		if (scalar) {
			auto range = scalarIndex.equal_range(scalarKey(v));
			for (auto it = range.first; it != range.second; ++it)
				if (constants[it->second].strictEquals(v) && constants[it->second].fw == v.fw && !(v.type == ValueType::FLOAT && std::signbit(constants[it->second].fVal) != std::signbit(v.fVal)))
					return it->second; // 0.0 and -0.0 are two constants
		} else {
			for (int i : otherIndex)
				if (constants[i].strictEquals(v) && (v.type != ValueType::INSTANCE || constants[i].ref == v.ref) && !(v.type == ValueType::FIXED && (v.fw & 0x0F) >= 9 && std::signbit(constants[i].fVal) != std::signbit(v.fVal))) // 0.0f32 and -0.0f32 are two constants
					return i;
		}
		markLiteral(v);
		constants.push_back(v);
		int idx = static_cast<int>(constants.size() - 1);
		indexed = constants.size();
		if (scalar)
			scalarIndex.emplace(scalarKey(v), idx);
		else
			otherIndex.push_back(idx);
		return idx;
	}
};

inline FunctionObject::~FunctionObject() {
	if (origin)
		return; // the chunks belong to the original
	for (auto &p : params) {
		delete p.defaultChunk;
	}
	for (auto *c : defaultRetChunks) {
		delete c;
	}
	delete chunk;
}
struct LoopContext {
	int startAddress;
	int stepAddress;
	vector<int> breakJumps;
	vector<int> continueJumps;
	bool isForEach;
	int startLocalCount;
	int iteratorSlot;
	bool isSwitch = false; // `continue` skips switches and continues the enclosing loop
};
struct Local {
	string name;
	int depth;
	bool isConst = false;
	bool hasKnownValue = false;
	Value knownValue{};
	bool hasConstColl = false; // `let const xs = [1, 2, 3]`: the constant list, so `x is in xs` reads it in place (D154)
	Value constColl{};
	bool hasKnownType = false;
	ValueType knownType = ValueType::NOTYPE;
	std::shared_ptr<TypeSpec> spec{}; // declared type: every store is checked
	string specOwner{}; // `let r = @x`: the variable that declared spec, for the error message
};
struct ExceptionHandler {
	Chunk *chunk = nullptr; // where catchAddress points: a thrown Warning looks ahead at the OP_CATCH list there
	int catchAddress;
	int finallyAddress;
	int stackDepth;
	int scopeDepth;
	bool isInsideFinally = false;
	bool shielded = false; // g_hot.shielded when the try statement was entered
};
struct CallFrame {
	FunctionObject *function;
	uint8_t *ip;
	int basePointer;
	bool switchedGlobals = false; // the call switched into another module's globals; the caller's are on VM::globalsStack
	vector<Value> cacheKey;
	Value singleCacheKey = Value::NoType();
	vector<ExceptionHandler> handlerStack;
};
// an operator applied to operand types it does not support (the VM turns it into a TypeError)
struct OperandTypeError : std::runtime_error {
	using std::runtime_error::runtime_error;
};
[[noreturn]] void throwOpError(const std::runtime_error &e, int line, int col);
void requireOrderable(const Value &a, const Value &b, int line, int col);
void printWarning(const LangError &w); // a Warning: thrown if an enclosing try catches it, else printed and execution continues
extern std::vector<std::string> g_scriptArgs; // System.Args(): the script path and the words after it (set by ymm; empty in a native program)
// ruling 3 (2026-12-14): a plain binding of an object that something else already holds runs its __copy__ and binds the result (the object that
// the call or the constructor just made, held by nothing else, is moved in: no copy). True when v was replaced.
bool bindCopyHook(Value &v, int line = 0, int col = 0, long extraHolders = 0);
// `@` binding of an object with __ref__ from inside an instruction that cannot hand the call to the main loop: true and `out` = what __ref__ returned
// when it names another object (the object itself means a plain reference)
bool bindRefHook(const Value &v, Value &out, int line = 0, int col = 0);
void runExitDestructors(); // program end: __destruct__ of every object still alive, oldest first
bool warningCaught(const LangError &w); // does a try anywhere on the call stack catch it?
long long rangeLength(const RangeObject *r);
void checkRangeBounds(const Value &a, const Value &b, const Value &c, int line, int col); // numbers only, integers up to 2**53
Value EvaluateConstBinary(TokenType op, const Value &a, const Value &b);
Value EvaluateConstBinaryAt(int line, int col, TokenType op, const Value &a, const Value &b);
// what a running program needs besides the VM: the globals, the built-in modules and functions, and the methods of built-in values
struct Interpreter {
	std::shared_ptr<Env> env;
	using ModuleLoader =
		std::function<void(std::shared_ptr<Env>, const vector<string> &)>;
	std::unordered_map<string, ModuleLoader> modules;
	bool builtinModule(const string &name) const; // in `modules`, and no installed library has its name
	void resolveImport(std::string lib, std::vector<std::string> sym, std::shared_ptr<Env> targetEnv);
	void bindLibrary(void (*load)(std::shared_ptr<Env>, const std::vector<std::string> &), const std::shared_ptr<Env> &target, const std::vector<std::string> &names);
	// a library that is linked into the program (`ymm -t --static`): its entry point, found by the module's name in lower case before any file is searched
	static bool addStaticModule(const std::string &lowerName, void (*load)(std::shared_ptr<Env>, const std::vector<std::string> &));
#ifdef YLANG_HOST_TABLE
	Interpreter() { init(); }
#else
	Interpreter(); // out of line: libraries built before init() existed call it
#endif
	void init(); // the built-in functions, classes and modules
	Value nativePrint(const vector<Value> &args, int l, int c, bool newline = true, bool toStderr = false); // toStderr: eprint / eprintln, the whole line goes out in one write
	bool runInstanceMethod(const Value &v, const std::string &method, std::string &out, int l, int c);
	void registerStdLib();
	void registerIoModules();
	void registerFileStreamModule();
	void registerTimeModule();
	void registerSerialModule();
	void registerEventsModule();
	void registerMathModules();
	void registerRegexModule();
	void registerJsonModule(); // src/stdlib/json.cpp
	void registerStdlib2Modules(); // src/stdlib/stdlib2.cpp: Process, Hash, Encoding, Csv, Itertools, Collections
	void registerBuiltins();
	void registerFfi();
	Value Resolve_methods(MethodCallExpr *m);
	Value callFunction(const Value &fn, const Value *args, size_t n, int line, int col); // a callback of a native method: callNested with this program's globals
	Value eval(Expr *e);
};
// ---------------- JIT ----------------

// `import a, b from Lib` / `import * from Lib` into the globals of a file; the same names again are harmless
void importNames(const std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> &load, const std::string &lib, const std::vector<std::string> &symbols, const std::shared_ptr<Env> &globals);

// ------------ BYTECODE VM ------------
struct CTLEAbort : public std::exception {};

// the stamp every library carries (include/ylang/abi.hpp); the sizes are those of the objects a library shares with ymm
extern "C" {
YLANG_ABI_EXPORT inline const YlangAbiStamp ylang_abi_stamp = {YLANG_ABI_VERSION, (unsigned)sizeof(Value), (unsigned)sizeof(ClassObject),
	(unsigned)sizeof(InstanceObject), (unsigned)sizeof(FunctionObject), (unsigned)sizeof(Interpreter)};
#ifdef YLANG_LIBRARY
YLANG_ABI_EXPORT void YlangLoadModule(std::shared_ptr<Env> env, const std::vector<std::string> &symbols); // the entry point that the library defines
#ifdef _WIN32
YLANG_ABI_EXPORT inline const YlangAbiStamp *ylang_abi_stamp_at() { return &ylang_abi_stamp; } // cl exports an inline variable only when an exported function uses it (g++ of MinGW: the same table, so the same)
#endif
#endif
}

#ifdef YLANG_HOST_TABLE // the functions above that a library calls: those of the program that loaded it
inline Value *deadRefTarget() { return ylangHost().deadRefTarget(); }
inline void throwDeadReference() { ylangHost().throwDeadReference(); std::abort(); } // it never comes back
inline void registerDestructible(InstanceObject *o) { ylangHost().registerDestructible(o); }
inline InstanceObject::~InstanceObject() { ylangHost().destroyInstance(this); }
inline TaskCtx *taskCtxInit() { return ylangHost().taskCtxInit(); }
inline void normalizeVectorElements(std::vector<Value> &v) { ylangHost().normalizeVectorElements(v); }
inline std::string valueToString(const Value &v, int l, int c) { std::string s; ylangHost().valueToString(v, l, c, s); return s; }
inline void DeclaredRefObject::checkStore(const Value &v, int l, int c) { ylangHost().checkStore(*this, v, l, c); }
inline bool Value::isTruthy() const { return ylangHost().isTruthy(*this); }
inline bool Value::strictEquals(const Value &o) const { return ylangHost().strictEquals(*this, o); }
inline size_t ValueHash::operator()(const Value &v) const { return ylangHost().hash(v); }
inline Value Value::BigInt(const std::string &digits) { Value v; ylangHost().bigInt(digits, v); return v; }
inline void Env::set(const string &n, Value v, bool locked, bool isConstVar) { ylangHost().envSet(*this, n, v, locked, isConstVar); }
inline Value Env::get(const string &n) { Value v; ylangHost().envGet(*this, n, v); return v; }
inline void Env::assign(const string &n, Value v) { ylangHost().envAssign(*this, n, v); }
inline void Env::declare(const string &n, Value v, bool locked, bool isConstVar) { ylangHost().envDeclare(*this, n, v, locked, isConstVar); }
inline void printWarning(const LangError &w) { ylangHost().printWarning(w); }
inline std::string bigIntToString(BigIntObject *big) { std::string s; ylangHost().bigIntToString(big, s); return s; }
inline LangError makeError(const string &type, const string &message, int line, int col) { LangError e(type, message, 0, line, col); ylangHost().makeError(type, message, line, col, e); return e; }
inline long long rangeLength(const RangeObject *r) { return ylangHost().rangeLength(r); }
inline void Interpreter::init() { ylangHost().initInterpreter(*this); }
inline void Interpreter::resolveImport(std::string lib, std::vector<std::string> sym, std::shared_ptr<Env> to) { ylangHost().resolveImport(*this, lib, sym, to); }
inline Value Interpreter::Resolve_methods(MethodCallExpr *m) { Value v; ylangHost().resolveMethods(*this, m, v); return v; }
inline Value deepCopy(const Value &v) { return ylangHost().deepCopy(v); }
inline bool isSharedMutable(const Value &v) { return ylangHost().isSharedMutable(v); }
inline Value weakResolveSlow(const Value &v) { return ylangHost().weakResolveSlow(v); }
inline bool lessValue(const Value &a, const Value &b, const std::shared_ptr<Env> &globals, const std::function<Value(MethodCallExpr *)> &methodResolver,
	const std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> &importResolver) { return ylangHost().lessValue(a, b, globals, methodResolver, importResolver); }
inline bool BigIntObject::operator<(const BigIntObject &o) const { return ylangHost().bigIntOp(YBIG_LESS, *this, o, 0, nullptr, nullptr); }
inline BigIntObject BigIntObject::absAdd(const BigIntObject &o) const { BigIntObject r(0); ylangHost().bigIntOp(YBIG_ABS_ADD, *this, o, 0, &r, nullptr); return r; }
inline BigIntObject BigIntObject::absSub(const BigIntObject &o) const { BigIntObject r(0); ylangHost().bigIntOp(YBIG_ABS_SUB, *this, o, 0, &r, nullptr); return r; }
inline BigIntObject BigIntObject::operator+(const BigIntObject &o) const { BigIntObject r(0); ylangHost().bigIntOp(YBIG_ADD, *this, o, 0, &r, nullptr); return r; }
inline BigIntObject BigIntObject::operator-(const BigIntObject &o) const { BigIntObject r(0); ylangHost().bigIntOp(YBIG_SUB, *this, o, 0, &r, nullptr); return r; }
inline BigIntObject BigIntObject::operator&(const BigIntObject &o) const { BigIntObject r(0); ylangHost().bigIntOp(YBIG_AND, *this, o, 0, &r, nullptr); return r; }
inline BigIntObject BigIntObject::operator|(const BigIntObject &o) const { BigIntObject r(0); ylangHost().bigIntOp(YBIG_OR, *this, o, 0, &r, nullptr); return r; }
inline BigIntObject BigIntObject::operator^(const BigIntObject &o) const { BigIntObject r(0); ylangHost().bigIntOp(YBIG_XOR, *this, o, 0, &r, nullptr); return r; }
inline BigIntObject BigIntObject::operator<<(long long n) const { BigIntObject r(0); ylangHost().bigIntOp(YBIG_SHL, *this, *this, n, &r, nullptr); return r; }
inline BigIntObject BigIntObject::operator>>(long long n) const { BigIntObject r(0); ylangHost().bigIntOp(YBIG_SHR, *this, *this, n, &r, nullptr); return r; }
inline void BigIntObject::lshift(int n) { BigIntObject r(0); ylangHost().bigIntOp(YBIG_LSHIFT, *this, *this, n, &r, nullptr); chunks = std::move(r.chunks); isNegative = r.isNegative; }
inline Value BigIntObject::pow(Value a, Value b) { return ylangHost().bigIntPow(std::move(a), std::move(b)); }
inline Value shallowCopy(const Value &v) { return ylangHost().shallowCopy(v); }
inline Value applyCopy(const Value &v, CopyMode m) { return ylangHost().applyCopy(v, m); }
inline Value defaultOf(ValueType t) { return ylangHost().defaultOf((int)t); }
inline void printValue(const Value &v) { ylangHost().printValue(v); }
inline Value Value::Fixed(uint8_t kind, long long bits) { Value v; ylangHost().newFixed(kind, bits, v); return v; }
inline Value Value::FixedFloat(uint8_t kind, double d) { Value v; ylangHost().newFixedFloat(kind, d, v); return v; }
inline Value Value::Range(double s, double e, double st, bool si, bool ei, bool f, bool locked, bool isConst) { Value v; ylangHost().newRange(s, e, st, si, ei, f, locked, isConst, v); return v; }
inline Value Value::Instance(Value classObj) { Value v; ylangHost().newInstance(classObj, v); return v; }
inline Value Interpreter::callFunction(const Value &fn, const Value *args, size_t n, int line, int col) { Value v; ylangHost().callFunction(*this, fn, args, n, line, col, v); return v; }
inline std::vector<uint32_t> BigIntObject::karatsubaMul(const std::vector<uint32_t> &a, const std::vector<uint32_t> &b) { std::vector<uint32_t> r; ylangHost().bigIntMul(a, b, r); return r; }
inline std::pair<BigIntObject, BigIntObject> BigIntObject::divMod(const BigIntObject &o) const { BigIntObject q(0), r(0); ylangHost().bigIntOp(YBIG_DIVMOD, *this, o, 0, &q, &r); return {std::move(q), std::move(r)}; }
#endif

#endif // YLANG_OBJECTS_HPP
