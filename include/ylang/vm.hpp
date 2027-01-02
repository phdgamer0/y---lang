#pragma once
#ifndef YLANG_VM_HPP
#define YLANG_VM_HPP
#include "compiler.hpp"
#include "parser.hpp"
#include <algorithm>
#include <deque>
#include <optional>
struct VM;
// nested calls the program may make before RecursionError (`ymm --max-depth N`, ymm.json "max_call_depth", env YMM_MAX_DEPTH)
YLANG_SHARED(long, g_maxCallDepth, = 20000);
inline std::string recursionText() { return "Maximum recursion depth exceeded (" + std::to_string(g_maxCallDepth) + " nested calls). Check the base case of the recursive function."; }

// does calling `c` take a call level? A built-in function does not, nor a class without a constructor written in y-- (native programs count the same way)
inline bool takesFrame(const Value &c) {
	if (c.type != ValueType::CLASS) return c.type != ValueType::NATIVE_FUNCTION;
	const auto *ctor = static_cast<ClassObject *>(c.ref.get())->findCtor();
	return ctor && ctor->func.type != ValueType::NATIVE_FUNCTION;
}

// a string literal stored in a container or bound as a default must not stay the shared constant: in-place string methods would work on a throw-away copy
inline Value ownString(Value v) {
	if (v.type == ValueType::STRING && v.ref && static_cast<StringObject *>(v.ref.get())->literal) {
		bool c = v.isConst, l = v.isLocked;
		v = Value::String(static_cast<StringObject *>(v.ref.get())->value);
		v.isConst = c;
		v.isLocked = l;
	}
	return v;
}
inline void ownStored(Value &v) { if (v.type == ValueType::STRING && static_cast<StringObject *>(v.ref.get())->literal) v = ownString(std::move(v)); } // before a list, dict or tuple slot takes v

struct VM {
	VM(const VM &) = delete;
	VM &operator=(const VM &) = delete;
	VM(VM &&) = delete;
	VM &operator=(VM &&) = delete;
	int ctleTicks = 0;
	bool isCTLE = false;
	bool taskRoot = false; // the VM that runs the body of a spawned task (src/conc.cpp): its outermost function may not return a reference
	int runBaseOverride = -1; // >= 0: the next run() puts its locals at this stack index (a default-value chunk reads earlier parameters)
	std::vector<Value> stack;
	std::shared_ptr<Env> globals;
	string moduleDir; // directory of the module this VM runs ("" for the main program)
	std::vector<std::shared_ptr<Env>> globalsStack; // the globals of callers, one per frame with switchedGlobals
	std::shared_ptr<Env> homeGlobals; // the main program's globals, once a module has been imported
	std::function<Value(MethodCallExpr *)> methodResolver;
	std::vector<CallFrame> frames;
	std::vector<Chunk *> runChunks; // the chunks run() is executing (outermost first): their constants are GC roots
	std::shared_ptr<StackLife> stackLife; // lets references to locals see that the local died
	std::deque<Value> pendingErrors;		  // one per active run(): the error a finally block is running for
	std::unordered_set<std::string> importStack;
	std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> importResolver;
	CallFrame *frame;
	uint8_t *ip;
	bool printOutput;
	size_t stackLimit = 65000; // OP_CALL refuses to go deeper (the stack never reallocates: references point into it)
	VM() : VM(0) {}
	// taskSlots > 0: the body of a spawned task: a value stack of that many slots (concurrency: 64 KB by default), RecursionError past it
	explicit VM(size_t taskSlots) {
		taskCtx().activeVMs.push_back(this);
		globals = std::make_shared<Env>();
		// the outermost VM runs the program: room for 20,000 nested calls with a few dozen locals each; nested VMs (dunders) stay small
		const bool outermost = taskSlots == 0 && taskCtx().activeVMs.size() == 1;
		// 26 slots per frame at the default depth; a larger --max-depth gets a longer value stack (reserved once: references point into it)
		const size_t slots = std::max<size_t>(520000, (size_t)g_maxCallDepth * 26);
		stackLimit = taskSlots ? taskSlots : outermost ? slots : 65000;
		stack.reserve(taskSlots ? taskSlots + 64 : outermost ? slots + 4288 : 65536);
		stackLife = std::make_shared<StackLife>(&stack);
		frame = nullptr;
		ip = nullptr;
		printOutput = false;
	}
	~VM() {
		if (active)
			leave();
	}
	bool active = true; // in activeVMs; false only for a finished VM that callNested keeps for the next call
	void leave() {
		auto &vms = taskCtx().activeVMs;
		vms.erase(std::remove(vms.begin(), vms.end(), this), vms.end());
		active = false;
	}
	void markObject(HeapObject *obj);
	void markChunk(Chunk *c); // the constants of a code chunk (folded containers must outlive every collection)
	void markValue(Value &v, int depth = 0) {
		if (g_hot.gcKillTarget && v.ref.get() == g_hot.gcKillTarget) { // `delete`: a surviving reference to the destroyed object
			v = Value::NoType();
			return;
		}
		if (v.ref)
			markObject(v.ref.get());
		if (v.type == ValueType::REFERENCE && depth < 100) {
			Value *p = v.get_ptr_probe();
			if (p && p != &v)
				markValue(*p, depth + 1);
		}
	}
	void markEnv(Env *env) {
		if (!env)
			return;
		for (auto &kv : env->vars) {
			markValue(kv.second.value);
			if (kv.second.alias)
				markValue(*kv.second.alias);
		}
		if (env->parent)
			markEnv(env->parent.get());
	}
	void raisePendingWarning();
	void gc_collect();
	void gcMarkRoots();                    // clears every mark, then marks what the program can still reach
	void gcMarkHeld();                     // and what only C++ code holds
	void deleteInstance(const Value &v); // `delete x`: __destruct__ now, then every other reference to the object reads NoType
	void run(Chunk &chunk);

 public:
	Value prepareIterable(Value collection, int line, int col, bool ownKeys = false); // also used by transpiled comprehensions

 private:
	void callValue(Value callee, int argCount, int line, int col);
	// `prior`: the parameters before this one, already bound; the default expression sees them as its first locals
	Value executeDefault(Chunk *defaultChunk, int /*line*/, const std::vector<Value> &prior = {}) {
		if (!defaultChunk)
			return Value::None();
		VM tempVM;
		tempVM.globals = this->globals;
		tempVM.methodResolver = this->methodResolver;
		if (!prior.empty()) {
			tempVM.stack = prior;
			tempVM.runBaseOverride = 0;
		}
		tempVM.run(*defaultChunk);
		if (tempVM.stack.empty())
			return Value::None();
		return ownString(tempVM.stack.back());
	}
	// flatten: the hot pushes inline std::vector::push_back instead of calling it
	[[gnu::always_inline]] void push(const Value &v) { stack.push_back(v); }
	[[gnu::always_inline]] Value pop() {
		// if (stack.empty()) throw UnderflowError("Stack underflow", 0, 0);
		Value v = std::move(stack.back());
		stack.pop_back();
		return v;
	}
};

// a function runs against its own module's globals; the frame remembers the caller's so OP_RETURN / unwinding restore them
inline void switchGlobals(VM &vm, FunctionObject *f, CallFrame &nf) {
	const std::shared_ptr<Env> &want = f->module ? f->module->env : vm.homeGlobals;
	if (want && want != vm.globals) {
		nf.switchedGlobals = true;
		vm.globalsStack.push_back(std::move(vm.globals));
		vm.globals = want;
	}
}
// Runs fn(args) to its end on a VM of its own, as a direct call would (a dunder, a callback of a native function, a field initialiser).
Value callNested(const std::shared_ptr<Env> &globals, const std::function<Value(MethodCallExpr *)> &methodResolver, const std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> &importResolver, const Value &fn, const Value *args, size_t n, int line, int col);
// only classes and objects have the reflection properties (__parents__, __mro__, ...)
bool isReflectionName(const std::string &name);
void initErrorFields(InstanceObject *inst);
// list(obj) for an object with __traverse__ (a list/tuple/string, or an iterator object driven through __advance__(step))
std::pair<bool, Value> traverseToList(Value obj, std::shared_ptr<Env> globals, std::function<Value(MethodCallExpr *)> methodResolver, std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> importResolver, int l, int c);
bool setOrder(const Value &a, const Value &b, int mode, bool &res);
bool numExactEqual(const Value &a, const Value &b); // int / bigint / float equal by value, no rounding
bool orderLess(const Value &a, const Value &b, const std::shared_ptr<Env> &globals, const std::function<Value(MethodCallExpr *)> &methodResolver, const std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> &importResolver);

Value indexValue(Value base, const Value &index, int line, int col);
Value buildSlice(Value start, Value end, Value step, int line, int col); // `a:b:c`; TypeError unless each part is an integer or left out
// declared types: throw TypeError unless v fits; returns the alternative it matched
std::string typeSpecName(ValueType t);
int typeFitScore(ValueType want, ValueType got);
bool coerceToType(Value &v, ValueType want);
const TypeSpec *enforceType(Value &v, const std::shared_ptr<TypeSpec> &spec, const std::string &what, int line, int col);
void checkFitOnly(const Value &v, const std::shared_ptr<TypeSpec> &spec, const std::string &what, int line, int col); // enforceType's check without attaching anything to v (D159)
bool valueFitsType(const Value &v, const TypeSpec &spec);
bool valueFitsTypeExact(const Value &v, const TypeSpec &spec); // a member of the union holds the value as it is
void checkRefLoop(const Value &nv, const Value *dst, int line, int col);
void pointAgain(Value &slot, const Value &ref, int line, int col);
inline void constPlace(Value &ref, bool c) { ref.isConst = ref.frozen = c; } // a reference to a place inside a const
constexpr uint8_t FW_REF_BIGINT = 0x20; // Value::fw of a REFERENCE bound to a parameter of type bigint: a small bigint is held as an int, and it may grow
bool lockForbids(const Value &ref, const Value &target, const Value &v); // a locked target reached through `ref` cannot hold a value of v's type
inline bool refTakes(const Value &ref, const Value &v) { return ref.type != ValueType::REFERENCE || !ref.ref || static_cast<RefObject *>(ref.ref.get())->takes(v); } // checkRefWrite has nothing to do
void checkRefWrite(const Value &ref, const Value &v, int line, int col); // write through @xs[i] / @d[k]
void checkElementWrite(const Value &container, const Value &elem, int line, int col); // list/set/vector
void checkDictWrite(const Value &dict, const Value &key, const Value &val, int line, int col);
bool errorTypeMatches(const std::string &errType, const std::string &catchType);

// built-in classes (src/error_runtime.cpp): Error and its hierarchy, and Enum
ClassObject *builtinClass(const string &name);
void registerBuiltinClasses(Env &env);
void markBuiltinClasses(VM &vm);
bool classIsA(ClassObject *cls, const string &ancestor);
YLANG_EXTERN_SHARED(bool, g_userHooks);
bool typeStays(const ParamSpec &p, const Value &v); // binding the collection v to the declared type of p converts nothing in it and gives no row a type
// D159: the callee only reads this collection, so the call hands over the caller's own one instead of a shallow copy
inline bool readInPlace(const ParamSpec &p, const Value &v) {
	if (!p.readOnly || g_userHooks || (v.type != ValueType::LIST && v.type != ValueType::DICT && v.type != ValueType::SET && v.type != ValueType::TUPLE) || (p.spec && !typeStays(p, v)))
		return false;
	if (v.type == ValueType::LIST) {
		if (v.isConst) // the copy marks the rows and objects of a const list const
			for (const auto &e : static_cast<ListObject *>(v.ref.get())->elements)
				if (isSharedMutable(e))
					return false;
		return true;
	}
	if (v.type == ValueType::DICT) {
		if (v.isConst)
			for (const auto &kv : static_cast<DictObject *>(v.ref.get())->items)
				if (isSharedMutable(kv.second))
					return false;
		return !isModuleValue(v);
	}
	return true;
}
bool paramFits(const ParamSpec &p, const Value &v); // the argument v fits the type of parameter p, and binding it converts and attaches nothing
bool isEnumTypeName(const string &name); // a class name written as a type that names an enum in the running program
bool enumFitsValue(ClassObject *cls, const Value &v); // `x: Color`: v is one of the enum's member values
Value errorInstance(const LangError &e);								// the error as a program sees it in `catch ... as e`
bool errorValueMatches(const Value &err, const string &catchType); // `catch catchType` takes err
// passThrough: the error only travels on (no catch matched / a finally ended), it was not caught and thrown again
LangError buildThrownError(const Value &v, int line, int col, bool passThrough); // v must be an error value
bool isThrowableValue(const Value &v);
[[noreturn]] void throwErrorValue(const Value &v, int line, int col, bool passThrough = false);
// __function_names__, __variable_names__, __variable_pairs__, __parents__ of a class or instance (src/reflection.cpp)
bool reflectProperty(const Value &obj, const string &name, Value &out);
#ifdef YLANG_HOST_TABLE
inline void VM::run(Chunk &c) { ylangHost().run(*this, c); }
inline void VM::markObject(HeapObject *o) { ylangHost().markObject(*this, o); }
inline bool typeStays(const ParamSpec &p, const Value &v) { return ylangHost().typeStays(p, v); }
inline Value callNested(const std::shared_ptr<Env> &globals, const std::function<Value(MethodCallExpr *)> &methodResolver, const std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> &importResolver, const Value &fn, const Value *args, size_t n, int line, int col) {
	Value v;
	ylangHost().callNested(globals, methodResolver, importResolver, fn, args, n, line, col, v);
	return v;
}
inline ClassObject *builtinClass(const string &name) { return ylangHost().builtinClass(name); }
inline bool classIsA(ClassObject *cls, const string &ancestor) { return ylangHost().classIsA(cls, ancestor); }
inline Value errorInstance(const LangError &e) { Value v; ylangHost().errorInstance(e, v); return v; }
#endif
#endif // YLANG_VM_HPP
