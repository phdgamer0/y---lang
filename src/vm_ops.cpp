#include "ylang/vm.hpp"
#include "ylang/conc_hook.hpp"
#include "ylang/fixed.hpp"
#include "ylang/diagnostics.hpp"
#include "readonly_param.hpp"
#include <cstdlib>
#include <mutex>
#include <unordered_map>
#include <utility>
#include "ylang/type_test.hpp"
#include <unistd.h>
bool g_userHooks = false; // some class has a `__name__` method besides the constructor: it can run without a call in the text, so D159's proof does not hold
Value fileLines(FileObject *f, int l, int c); // src/stdlib/filestream.cpp

void VM::markChunk(Chunk *c) {
	if (!c)
		return;
	for (Value &k : c->constants)
		if (k.ref)
			markValue(k);
}

void VM::markObject(HeapObject *obj) {
		if (!obj || obj->gc_marked)
			return;
		// a very long chain of objects would recurse until the C stack is gone: past a depth, objects wait in a list
		int &depth = g_hot.markDepth;
		auto &pending = taskCtx().markPending;
		if (depth >= 500) {
			pending.push_back(obj);
			return;
		}
		struct Scope {
			VM *vm;
			~Scope() {
				if (--g_hot.markDepth == 0 && !g_hot.markDraining) {
					g_hot.markDraining = true;
					auto &pend = taskCtx().markPending;
					while (!pend.empty()) {
						HeapObject *o = pend.back();
						pend.pop_back();
						vm->markObject(o);
					}
					g_hot.markDraining = false;
				}
			}
		} scope{this};
		depth++;
		obj->gc_marked = true;
		switch (obj->type) {
		case ValueType::LIST: {
			for (auto &v : static_cast<ListObject *>(obj)->elements)
				markValue(v);
			break;
		}
		case ValueType::TUPLE: {
			for (auto &v : static_cast<TupleObject *>(obj)->elements)
				markValue(v);
			break;
		}
		case ValueType::SET: {
			for (auto &v : static_cast<SetObject *>(obj)->elements)
				markValue(const_cast<Value &>(v));
			break;
		}
		case ValueType::DICT: {
			for (auto &kv : static_cast<DictObject *>(obj)->items) {
				markValue(const_cast<Value &>(kv.first));
				markValue(kv.second);
			}
			break;
		}
		case ValueType::PAIRED: {
			for (auto &kv : static_cast<PairedObject *>(obj)->pairs) {
				markValue(kv.first);
				markValue(kv.second);
			}
			break;
		}
		case ValueType::VECTOR: {
			for (auto &v : static_cast<VectorObject *>(obj)->elements)
				markValue(v);
			break;
		}
		case ValueType::FUNCTION: {
			auto *f = static_cast<FunctionObject *>(obj);
			// constants of the code (a list, dict or tuple the compiler folded) are part of the function: never garbage
			markChunk(f->chunk);
			for (Chunk *c : f->defaultRetChunks)
				markChunk(c);
			if (f->closure)
				markEnv(f->closure.get());
			for (auto &v : f->captured) // `<<xs, @ys>>`: a closure that outlives the variables is the only holder of what they held
				markValue(v);
			if (f->origin)
				markObject(f->origin.get());
			for (auto &kv : f->cache) {
				for (auto &v : kv.first)
					markValue(const_cast<Value &>(v));
				markValue(const_cast<Value &>(kv.second));
			}
			for (auto &kv : f->singleArgCache) {
				markValue(const_cast<Value &>(kv.first));
				markValue(kv.second);
			}
			break;
		}
		case ValueType::CLASS: {
			auto *c = static_cast<ClassObject *>(obj);
			for (auto &v : c->parents)
				markValue(v);
			for (auto &kv : c->staticFields)
				markValue(kv.second);
			for (auto &kv : c->methods)
				markValue(kv.second.func);
			break;
		}
		case ValueType::INSTANCE: {
			auto *inst = static_cast<InstanceObject *>(obj);
			if (inst->klass)
				markObject(inst->klass);
			for (auto &kv : inst->fields)
				markValue(kv.second);
			if (g_concMarkInstance)
				g_concMarkInstance(*this, inst);
			break;
		}
		case ValueType::NATIVE_FUNCTION: {
			for (auto &v : static_cast<NativeFunctionObject *>(obj)->held)
				markValue(v);
			break;
		}
		case ValueType::SUPER: {
			auto *s = static_cast<SuperObject *>(obj);
			markValue(s->instance);
			if (s->startClass)
				markObject(s->startClass);
			if (s->objClass)
				markObject(s->objClass);
			break;
		}
		case ValueType::OVERLOAD: {
			auto *o = static_cast<OverloadObject *>(obj);
			for (auto &v : o->overloads)
				markValue(v);
			for (auto &kv : o->signatureCache)
				markValue(kv.second);
			break;
		}
		case ValueType::REFERENCE: {
			if (auto *lr = dynamic_cast<ListRefObject *>(obj)) {
				if (auto l = lr->list.lock())
					markObject(l.get());
			} else if (auto *pr = dynamic_cast<PropRefObject *>(obj)) {
				if (pr->inst)
					markObject(pr->inst.get());
			} else if (auto *vr = dynamic_cast<VarRefObject *>(obj)) {
				if (vr->env)
					markEnv(vr->env.get());
			} else if (auto *sr = dynamic_cast<StackRefObject *>(obj)) { // a closure's `<<@a>>` whose variable is gone: the cell is the only holder of the value
				if (sr->closed)
					markValue(*sr->closed);
			} else if (auto *dr = dynamic_cast<DictRefObject *>(obj)) { // `@d["k"]` keeps the dict (and the entry's value) alive
				if (auto d = dr->dict.lock())
					markObject(d.get());
				markValue(dr->key);
			} else if (auto *ve = dynamic_cast<VectorRefObject *>(obj)) {
				if (auto v = ve->vec.lock())
					markObject(v.get());
			}
			break;
		}
		default:
			break;
		}
	}

void VM::gcMarkRoots() {
		HeapObject *curr = g_hot.gcHead;
		while (curr) {
			curr->gc_marked = false;
			curr = curr->gc_next;
		}
		std::vector<VM *> allVMs;
		if (g_allCtx) {
			for (TaskCtx *tc : *g_allCtx)
				allVMs.insert(allVMs.end(), tc->activeVMs.begin(), tc->activeVMs.end());
			if (g_concMarkRoots)
				g_concMarkRoots(*this);
		} else
			allVMs = taskCtx().activeVMs;
		for (VM *vm : allVMs) {
			for (Chunk *c : vm->runChunks)
				markChunk(c);
			for (auto &v : vm->stack)
				markValue(v);
			if (vm->globals)
				markEnv(vm->globals.get());
			for (auto &v : vm->pendingErrors)
				markValue(v);
			markBuiltinClasses(*vm);
			for (auto &m : loadedModules)
				markEnv(m->env.get());
			for (auto &g : vm->globalsStack)
				markEnv(g.get());
			markEnv(vm->homeGlobals.get());
			for (auto &f : vm->frames) {
				if (f.function)
					markObject(f.function);
				for (auto &v : f.cacheKey)
					markValue(v);
				markValue(f.singleCacheKey);
			}
		}
	}

namespace {
// Destructors. An instance of a class with __destruct__ is tracked here (oldest first by sequence number) so the exit pass
// can find the survivors. Leaked on purpose: it must outlive static destruction.
std::unordered_map<InstanceObject *, unsigned long long> &destructibles() {
	static auto *m = new std::unordered_map<InstanceObject *, unsigned long long>;
	return *m;
}
unsigned long long destructSeq = 0;

// run __destruct__ once on a live object; an error in it is shown as a Warning and goes no further
void runDestructor(const Value &self) {
	auto *inst = static_cast<InstanceObject *>(self.ref.get());
	inst->destructed = true; // before the call: it can never run twice, even if the destructor resurrects the object
	// What waits for the end of the scope that is being left (errors of its tasks, the warning of another failed destructor, the marks of an early exit or of an unwinding error)
	// is not this destructor's: seen from inside it would end it halfway, cancel its tasks and be reported as its failure
	struct Aside {
		const bool pending = std::exchange(g_hot.pendingWarning, false);
		const int early = std::exchange(g_hot.earlyExit, 0), unwinding = std::exchange(g_hot.unwinding, 0);
		std::unique_ptr<LangError> warning = std::move(taskCtx().pendingDestructorWarning);
		void (*const tasks)(bool) = g_concDestructor;
		Aside() { if (tasks) tasks(true); }
		~Aside() {
			if (tasks) tasks(false);
			if (warning) taskCtx().pendingDestructorWarning = std::move(warning); // only the first one waits
			g_hot.pendingWarning = pending || taskCtx().pendingDestructorWarning;
			g_hot.earlyExit = early;
			g_hot.unwinding = unwinding;
		}
	} aside;
	if (taskCtx().activeVMs.empty()) {
		// what a finished task had captured: a y-- __destruct__ has no VM to run on (docs/concurrency.md), but a C++ library still releases its resource (a socket)
		if (g_allCtx && &taskCtx() != g_allCtx->front())
			for (ClassObject *c : inst->klass->mro)
				if (auto d = c->methods.find("__destruct__"); d != c->methods.end()) {
					if (d->second.func.type == ValueType::NATIVE_FUNCTION)
						try { static_cast<NativeFunctionObject *>(d->second.func.ref.get())->func({self}, 0, 0); } catch (...) {}
					break;
				}
		return;
	}
	VM *vm = taskCtx().activeVMs.front();
	g_hot.destructorDepth++;
	try {
		tryCastDunder(self, "__destruct__", 0, 0, vm->globals, vm->methodResolver, vm->importResolver);
		if (g_hot.pendingWarning)
			vm->raisePendingWarning(); // tasks of its own that failed
	} catch (LangError &e) {
		try {
			if (g_concMergeUnwound)
				g_concMergeUnwound(e);
			LangError w("Warning", "__destruct__ of " + inst->klass->name + " failed: " + e.type + ": " + e.message, -7000000, e.line, e.col);
			w.file = e.file;
			if (warningCaught(w)) { // a `catch Warning` is waiting: the VM raises it at its next safe point (a destructor cannot throw from here)
				if (!taskCtx().pendingDestructorWarning)
					taskCtx().pendingDestructorWarning = std::make_unique<LangError>(w), g_hot.pendingWarning = true;
			} else {
				std::cout.flush();
				renderDiagnostic(std::cerr, toDiagnostic(w, true), diagSourceText, diagSourceName);
			}
		} catch (...) {
		}
	} catch (...) {
	}
	g_hot.destructorDepth--;
}
Value instanceValue(const std::shared_ptr<InstanceObject> &sp) {
	Value v;
	v.type = ValueType::INSTANCE;
	v.ref = sp;
	return v;
}
} // namespace

// objects with a __clone__ meet it inside deepCopy too (nested in a list/dict/object, or a `$param`)
static const bool cloneHookInstalled = [] {
	instanceCloneHook = +[](const Value &v, Value &out) {
		auto *inst = static_cast<InstanceObject *>(v.ref.get());
		bool has = false;
		for (auto *c : inst->klass->mro)
			has = has || c->methods.count("__clone__");
		if (!has || taskCtx().activeVMs.empty())
			return false;
		VM *vm = taskCtx().activeVMs.front();
		auto r = tryCastDunder(v, "__clone__", 0, 0, vm->globals, vm->methodResolver, vm->importResolver);
		if (r.first && (r.second.type == ValueType::NONE || r.second.type == ValueType::NOTYPE))
			throw TypeError("__clone__ must return the new object (it returned nothing)", 0, 0);
		out = r.second;
		return r.first;
	};
	return true;
}();

void VM::raisePendingWarning() {
	g_hot.earlyExit = 0; // a `return` that left task handles has dropped its frame (OP_SKIP set the mark and pendingWarning)
	if (g_concRaisePending)
		g_concRaisePending(); // a task that failed at a scope exit (throws); leaves g_hot.pendingWarning set while a destructor warning waits
	if (!taskCtx().pendingDestructorWarning) {
		g_hot.pendingWarning = false;
		return;
	}
	LangError w = *taskCtx().pendingDestructorWarning;
	taskCtx().pendingDestructorWarning.reset();
	g_hot.pendingWarning = false;
	throw w;
}

void registerDestructible(InstanceObject *inst) { inst->dseq = ++destructSeq; destructibles()[inst] = inst->dseq; }

// the last reference is gone: the fields are moved to a stand-in object (still whole, nothing cleared yet) and __destruct__
// runs on that. If it stores `self` somewhere the stand-in lives on as an ordinary object whose destructor never runs again.
void destroyInstance(InstanceObject *selfp) { // a library on Windows calls this from its own ~InstanceObject (library_host.hpp)
	InstanceObject &self = *selfp;
	if (self.needsDestruct) {
		destructibles().erase(&self);
		if (!self.destructed) {
			auto stand = std::make_shared<InstanceObject>(self.klass, false);
			stand->fields = std::move(self.fields);
			runDestructor(instanceValue(stand));
		}
	}
	// a long chain of objects (linked list) would free recursively and overflow the C stack: past a depth the fields
	// are queued and freed by the outermost destructor instead
	int &depth = g_hot.destroyDepth;
	auto &backlog = taskCtx().destroyBacklog;
	if (depth >= 200) {
		backlog.push_back(std::move(self.fields));
		return;
	}
	depth++;
	{ // ruling 2 (2026-12-14): the objects held in fields are destroyed newest first (C++: members in reverse declaration order), then the rest
		std::vector<std::pair<unsigned long long, std::string>> order;
		for (auto &kv : self.fields)
			if (kv.second.type == ValueType::INSTANCE && kv.second.ref) {
				auto *child = static_cast<InstanceObject *>(kv.second.ref.get());
				if (child->needsDestruct && !child->destructed)
					order.emplace_back(child->dseq, kv.first);
			}
		if (order.size() > 1) {
			std::sort(order.begin(), order.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
			for (auto &o : order)
				self.fields.erase(o.second);
		}
	}
	self.fields.clear();
	if (depth == 1)
		while (!backlog.empty()) {
			auto m = std::move(backlog.back());
			backlog.pop_back();
			m.clear();
		}
	depth--;
}
InstanceObject::~InstanceObject() { destroyInstance(this); }

std::vector<std::string> g_scriptArgs;
bool bindCopyHook(Value &v, int line, int col, long extraHolders) {
	if (v.type != ValueType::INSTANCE || !v.ref || v.ref.use_count() <= 1 + extraHolders || taskCtx().activeVMs.empty())
		return false;
	auto *inst = static_cast<InstanceObject *>(v.ref.get());
	if (!inst->klass->hasCopyHook())
		return false;
	// inside the __copy__ of an object, binding that same object (the receiver) is not a new copy: no recursion
	auto &copying = taskCtx().copying;
	for (const HeapObject *c : copying)
		if (c == v.ref.get())
			return false;
	struct Guard {
		std::vector<const HeapObject *> &c;
		Guard(std::vector<const HeapObject *> &cc, const HeapObject *h) : c(cc) { c.push_back(h); }
		~Guard() { c.pop_back(); }
	} guard(copying, v.ref.get());
	VM *vm = taskCtx().activeVMs.back();
	auto r = tryCastDunder(v, "__copy__", line, col, vm->globals, vm->methodResolver, vm->importResolver);
	if (!r.first)
		return false;
	Value made = r.second;
	made.isLocked = false;
	v = std::move(made);
	return true;
}

bool bindRefHook(const Value &v, Value &out, int line, int col) {
	if (v.type != ValueType::INSTANCE || !v.ref || taskCtx().activeVMs.empty())
		return false;
	auto *inst = static_cast<InstanceObject *>(v.ref.get());
	bool has = false;
	for (auto *c : inst->klass->mro)
		has = has || c->methods.count("__ref__");
	if (!has)
		return false;
	VM *vm = taskCtx().activeVMs.back();
	auto r = tryCastDunder(v, "__ref__", line, col, vm->globals, vm->methodResolver, vm->importResolver);
	if (!r.first || (r.second.type == ValueType::INSTANCE && r.second.ref == v.ref))
		return false;
	out = r.second;
	return true;
}

void runExitDestructors() {
	for (int round = 0; round < 100; round++) { // a destructor may create more destructible objects: they get their turn too
		std::vector<std::pair<unsigned long long, std::shared_ptr<InstanceObject>>> live;
		for (auto &kv : destructibles())
			if (!kv.first->destructed)
				if (auto sp = kv.first->weak_from_this().lock())
					live.emplace_back(kv.second, sp);
		if (live.empty())
			return;
		// ruling 2 (2026-12-14): survivors go newest first, like C++ statics; an object held in the field of another survivor is destroyed
		// right after its holder (the holder's destructor runs first), newest field first
		std::sort(live.begin(), live.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
		std::unordered_set<InstanceObject *> owned;
		for (auto &entry : live)
			for (auto &kv : entry.second->fields)
				if (kv.second.type == ValueType::INSTANCE && kv.second.ref)
					owned.insert(static_cast<InstanceObject *>(kv.second.ref.get()));
		std::function<void(const std::shared_ptr<InstanceObject> &)> destroy = [&](const std::shared_ptr<InstanceObject> &obj) {
			if (obj->destructed)
				return;
			runDestructor(instanceValue(obj));
			std::vector<std::pair<unsigned long long, std::shared_ptr<InstanceObject>>> kids;
			for (auto &kv : obj->fields)
				if (kv.second.type == ValueType::INSTANCE && kv.second.ref) {
					auto *child = static_cast<InstanceObject *>(kv.second.ref.get());
					if (child->needsDestruct && !child->destructed)
						if (auto sp = child->weak_from_this().lock())
							kids.emplace_back(child->dseq, sp);
				}
			std::sort(kids.begin(), kids.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
			for (auto &k : kids)
				destroy(k.second);
		};
		for (auto &entry : live)
			if (!owned.count(entry.second.get()))
				destroy(entry.second);
		for (auto &entry : live) // anything left (a cycle of holders): newest first
			destroy(entry.second);
	}
}

void VM::deleteInstance(const Value &v) {
	auto *inst = static_cast<InstanceObject *>(v.ref.get());
	if (inst->needsDestruct && !inst->destructed)
		runDestructor(v);
	inst->deleted = true;
	// the caller's copy is one reference; any more are other variables/elements/fields: find them and make them NoType
	if (v.ref.use_count() > 1 && g_hot.destructorDepth == 0) {
		g_hot.gcKillTarget = inst;
		gcMarkRoots();
		g_hot.gcKillTarget = nullptr;
	}
}

// What C++ code holds is no garbage either: the handler a library calls, a module it looked up, a value in a native frame. No root shows such a holder, but the
// counts do: an object that nothing marked is part of an unreachable circle only if all its references come from other unmarked objects. One with a
// reference more (or with none from them: it would have been freed) is held from outside, and everything it reaches is alive.
// A holder that is not counted here (a task's or a channel's own values) keeps its object: the safe side.
void VM::gcMarkHeld() {
	struct Count { long found = 0, all = 0; };
	std::unordered_map<const HeapObject *, Count> refs;
	std::unordered_set<const void *> shared; // an Env or a cell that several objects hold: its values are counted once
	auto ref = [&](const auto &p, long times = 1) {
		if (!p || p->gc_marked || p.use_count() == 0) // (0: borrowRef, no reference of its own)
			return;
		Count &c = refs[p.get()];
		c.found += times;
		c.all = p.use_count();
	};
	auto val = [&](const Value &v, long times = 1) { ref(v.ref, times); };
	auto env = [&](const Env *e) {
		for (; e && shared.insert(e).second; e = e->parent.get())
			for (auto &kv : e->vars)
				val(kv.second.value);
	};
	for (HeapObject *o = g_hot.gcHead; o; o = o->gc_next) {
		if (o->gc_marked)
			continue;
		switch (o->type) {
		case ValueType::LIST: for (auto &v : static_cast<ListObject *>(o)->elements) val(v); break;
		case ValueType::TUPLE: for (auto &v : static_cast<TupleObject *>(o)->elements) val(v); break;
		case ValueType::VECTOR: for (auto &v : static_cast<VectorObject *>(o)->elements) val(v); break;
		case ValueType::SET: for (auto &v : static_cast<SetObject *>(o)->elements) val(v); break;
		case ValueType::DICT: for (auto &kv : static_cast<DictObject *>(o)->items) { val(kv.first); val(kv.second); } break;
		case ValueType::PAIRED: for (auto &kv : static_cast<PairedObject *>(o)->pairs) { val(kv.first); val(kv.second); } break;
		case ValueType::FUNCTION: {
			auto *f = static_cast<FunctionObject *>(o);
			env(f->closure.get());
			ref(f->origin);
			for (auto &v : f->captured) val(v);
			for (auto &kv : f->cache) { for (auto &v : kv.first) val(v); val(kv.second); }
			for (auto &kv : f->singleArgCache) { val(kv.first); val(kv.second); }
			break;
		}
		case ValueType::CLASS: {
			auto *c = static_cast<ClassObject *>(o);
			for (auto &v : c->parents) val(v);
			for (auto &kv : c->staticFields) val(kv.second);
			for (auto &kv : c->methods) val(kv.second.func);
			break;
		}
		case ValueType::INSTANCE: ref(static_cast<InstanceObject *>(o)->klassHold); for (auto &kv : static_cast<InstanceObject *>(o)->fields) val(kv.second); break;
		case ValueType::NATIVE_FUNCTION: for (auto &v : static_cast<NativeFunctionObject *>(o)->held) val(v, 2); break; // a bound method: `func` captured it too
		case ValueType::SUPER: val(static_cast<SuperObject *>(o)->instance); break;
		case ValueType::OVERLOAD: {
			auto *l = static_cast<OverloadObject *>(o);
			for (auto &v : l->overloads) val(v);
			for (auto &kv : l->signatureCache) val(kv.second);
			break;
		}
		case ValueType::REFERENCE:
			if (auto *vr = dynamic_cast<VarRefObject *>(o)) env(vr->env.get());
			else if (auto *sr = dynamic_cast<StackRefObject *>(o)) { if (sr->closed && shared.insert(sr->closed.get()).second) val(*sr->closed); }
			else if (auto *dr = dynamic_cast<DictRefObject *>(o)) val(dr->key);
			else if (auto *pr = dynamic_cast<PropRefObject *>(o)) ref(pr->inst);
			break;
		default: break;
		}
	}
	std::vector<HeapObject *> held;
	for (HeapObject *o = g_hot.gcHead; o; o = o->gc_next)
		if (!o->gc_marked)
			if (auto it = refs.find(o); it == refs.end() || it->second.found < it->second.all)
				held.push_back(o);
	for (HeapObject *o : held)
		markObject(o);
}

// A collection marks every live object, so its cost grows with the heap. One every 50000 allocations made a program
// that keeps a large structure alive spend most of its time marking it again and again (quadratic in the heap size).
// The next collection now waits for twice as many allocations as there were live objects, at least 50000: the marking work
// stays in proportion to the allocation work. Small heaps behave exactly as before. The callers still test
// `g_hot.gcAllocCount > 50000`; the counter is set below zero here to make the wait longer.
void VM::gc_collect() {
		gcMarkRoots();
		gcMarkHeld();
		// objects about to be freed as unreachable garbage: every destructor runs first, while all of them are still whole
		// (a destructor may reach a sibling in the same cycle); then whatever they made reachable again is marked and kept
		std::vector<Value> doomed;
		for (HeapObject *c = g_hot.gcHead; c; c = c->gc_next)
			if (!c->gc_marked && c->type == ValueType::INSTANCE) {
				auto *inst = static_cast<InstanceObject *>(c);
				if (inst->needsDestruct && !inst->destructed)
					if (auto sp = inst->weak_from_this().lock())
						doomed.push_back(instanceValue(sp));
			}
		if (!doomed.empty()) {
			for (size_t i = doomed.size(); i-- > 0;) // g_hot.gcHead is the newest object: run oldest first
				if (!static_cast<InstanceObject *>(doomed[i].ref.get())->destructed)
					runDestructor(doomed[i]);
			doomed.clear();
			gcMarkRoots();
			gcMarkHeld();
		}
		g_hot.gcCursor = g_hot.gcHead;
		int live = 0;
		while (g_hot.gcCursor) {
			HeapObject *c = g_hot.gcCursor;
			if (!c->gc_marked)
				c->breakCycles();
			else if (live < 1000000000)
				live++;
			if (g_hot.gcCursor == c)
				g_hot.gcCursor = c->gc_next;
		}
		g_hot.gcAllocCount = 50000 - std::max(50000, 2 * live); // 0 for a small heap
	}

// y-- spelling of a type, for error messages
std::string typeSpecName(ValueType t) {
	if (t == ValueType::CLASS) return "class";
	if (t == ValueType::BIGINT) return "bigint()";
	return std::string(typeName(t)) + (t == ValueType::NONE || t == ValueType::NOTYPE ? "" : "()");
}
// an anonymous function has no name to quote
static std::string lambdaName(const FunctionObject *f) { return f->name.empty() ? "<lambda>" : f->name; }
// `c: Color` with Color an enum: the argument is a member's plain int / str, which the single-type coercion below would refuse
static bool enumSlot(const ParamSpec &p, const Value &v) {
	if (p.type != ValueType::INSTANCE || !p.spec || !p.spec->alts.empty() || p.spec->className.empty())
		return false;
	const Value &x = v.type == ValueType::REFERENCE && v.get_ptr_safe() ? *v.get_ptr_safe() : v;
	return x.type != ValueType::INSTANCE;
}
// How well a value of type `got` fits a parameter type `want`: -1 no, else a score (exact 10).
int typeFitScore(ValueType want, ValueType got) {
	if (want == ValueType::NOTYPE) return 2;
	if (want == got) return 10;
	if (want == ValueType::FLOAT && got == ValueType::INT) return 5;
	if (want == ValueType::FLOAT && got == ValueType::BOOL) return 3;
	if (want == ValueType::BIGINT && got == ValueType::INT) return 5;
	if (want == ValueType::INT && got == ValueType::BOOL) return 4;
	return -1;
}
// Convert `v` in place so it fits `want`; false if it cannot. Reference arguments stay references.
bool coerceToType(Value &v, ValueType want) {
	if (want == ValueType::NOTYPE || v.type == want || v.type == ValueType::OMIT_MARKER)
		return true;
	if (v.type == ValueType::REFERENCE) {
		Value *t = v.get_ptr_safe();
		return t && (t->type == want || (want == ValueType::BIGINT && t->type == ValueType::INT)); // a small bigint is held as an int
	}
	if (want == ValueType::FLOAT && v.type == ValueType::INT)
		v = Value::Float((double)v.asInt());
	else if (want == ValueType::FLOAT && v.type == ValueType::BOOL)
		v = Value::Float(v.bVal ? 1.0 : 0.0);
	else if (want == ValueType::INT && v.type == ValueType::FLOAT && v.fVal == std::floor(v.fVal) && std::fabs(v.fVal) < 9.2e18)
		v = Value::Int((long long)v.fVal); // only a whole float converts; 2.5 would silently lose its fraction
	else if (want == ValueType::INT && v.type == ValueType::FLOAT)
		return false;
	else if (want == ValueType::INT && v.type == ValueType::BOOL)
		v = Value::Int(v.bVal ? 1 : 0);
	else if (want == ValueType::BIGINT && v.type == ValueType::INT)
		v = Value::BigInt(v.asInt());
	else if (want == ValueType::FUNCTION && v.type == ValueType::NATIVE_FUNCTION)
		return true; // a built-in passed where `function[...]` is declared (`each(println, xs)`), as `let f: function[...] = println` already allows
	else
		return false;
	return true;
}
// does the element `e` have the type `s` as it is, without a conversion?
static bool exactElems(const Value &x, const TypeSpec &s);
static bool exactElem(const Value &e, const TypeSpec &s) {
	for (const auto &a : s.alts)
		if (exactElem(e, *a))
			return true;
	if (!s.alts.empty())
		return false;
	if (s.base == ValueType::NOTYPE)
		return true;
	if (e.type != s.base || (e.type == ValueType::FIXED && fwKind(e) != s.fw))
		return false;
	return s.args.empty() || exactElems(e, s);
}
static bool exactElems(const Value &x, const TypeSpec &s) {
	const std::shared_ptr<TypeSpec> *own = nullptr;
	const vector<Value> *es = nullptr;
	switch (x.type) {
	case ValueType::LIST: own = &static_cast<ListObject *>(x.ref.get())->elemSpec; es = &static_cast<ListObject *>(x.ref.get())->elements; break;
	case ValueType::VECTOR: own = &static_cast<VectorObject *>(x.ref.get())->elemSpec; es = &static_cast<VectorObject *>(x.ref.get())->elements; break;
	case ValueType::SET: own = &static_cast<SetObject *>(x.ref.get())->elemSpec; break;
	case ValueType::DICT: own = &static_cast<DictObject *>(x.ref.get())->elemSpec; break;
	case ValueType::TUPLE:
		es = &static_cast<TupleObject *>(x.ref.get())->elements;
		for (size_t i = 0; i < es->size() && !s.args.empty(); i++)
			if (!exactElem((*es)[i], *s.args[std::min(i, s.args.size() - 1)]))
				return false;
		return true;
	default: return true;
	}
	if (*own) // it was bound to a typed name: that type counts, also for an empty one
		return (*own)->str() == s.str();
	if (es) {
		for (const auto &e : *es)
			if (!exactElem(e, *s.args[0]))
				return false;
	} else if (x.type == ValueType::SET) {
		for (const auto &e : static_cast<SetObject *>(x.ref.get())->elements)
			if (!exactElem(e, *s.args[0]))
				return false;
	} else
		for (const auto &kv : static_cast<DictObject *>(x.ref.get())->items)
			if (!exactElem(kv.first, *s.args[0]) || (s.args.size() > 1 && !exactElem(kv.second, *s.args[1])))
				return false;
	return true;
}
// among overloads whose parameter has the kind of the argument: 0 is the closest (the object's own class, the very element types), 99 the most general.
// The strict checker ranks the same way (overloadScore, strict_calls.cpp).
static int fitDistance(const ParamSpec &p, const Value &v) {
	const Value &x = v.type == ValueType::REFERENCE && v.get_ptr_safe() ? *v.get_ptr_safe() : v;
	switch (x.type) {
	case ValueType::INSTANCE: {
		if (!p.spec || p.spec->className.empty())
			return 99;
		const string &want = p.spec->className;
		const size_t dot = want.rfind('.');
		const string name = dot == string::npos ? want : want.substr(dot + 1);
		const auto &mro = static_cast<InstanceObject *>(x.ref.get())->klass->mro;
		for (size_t i = 0; i < mro.size(); i++)
			if (mro[i]->name == name)
				return (int)std::min<size_t>(i, 98);
		return 98;
	}
	case ValueType::LIST: case ValueType::VECTOR: case ValueType::SET: case ValueType::DICT: case ValueType::TUPLE:
		if (!p.spec || p.spec->args.empty())
			return 99;
		return exactElems(x, *p.spec) ? 0 : 1;
	default: return 0;
	}
}
void VM::callValue(Value callee, int argCount, int line, int col) {
	if ((long)frames.size() >= g_maxCallDepth && takesFrame(callee)) // same limit as OP_CALL: methods and constructors go through here too
		throw RecursionError(recursionText(), line, col);
	FunctionObject *function = nullptr;
	NativeFunctionObject *nativeObj = nullptr;
	if (callee.type == ValueType::CLASS) { // reached through a module's dict (`mod.Box(1)`); OP_CALL builds instances inline
		Value instance = Value::Instance(callee);
		auto *cls = static_cast<ClassObject *>(callee.ref.get());
		const string &ctorName = magic_methods_to_string(Magic_Methods::__construct__);
		ClassObject *ctorOwner = nullptr;
		for (auto *ancestor : cls->mro)
			if (ancestor->methods.count(ctorName)) {
				ctorOwner = ancestor;
				break;
			}
		if (!ctorOwner) {
			stack.resize(stack.size() - argCount);
			stack.push_back(instance);
			return;
		}
		Value ownerVal;
		ownerVal.type = ValueType::CLASS;
		ownerVal.ref = callee.ref; // obj is the class being built, even for an inherited constructor
		stack.insert(stack.end() - argCount, {instance, ownerVal});
		callValue(ctorOwner->methods[ctorName].func, argCount + 2, line, col);
		return;
	}
	if (callee.type == ValueType::FUNCTION) {
		function = static_cast<FunctionObject *>(callee.ref.get());
	} else if (callee.type == ValueType::NATIVE_FUNCTION) {
		nativeObj = static_cast<NativeFunctionObject *>(callee.ref.get());
	} else if (callee.type == ValueType::OVERLOAD) {
		auto *ov = static_cast<OverloadObject *>(callee.ref.get());
		std::size_t sigHash = argCount;
		for (int i = 0; i < argCount; i++) {
			Value argVal = stack[stack.size() - argCount + i];
			ValueType checkType = argVal.type;
			if (argVal.type == ValueType::REFERENCE && argVal.get_ptr_safe() != nullptr) {
				checkType = argVal.get_ptr_safe()->type;
			}
			sigHash ^= std::hash<int>{}((int)checkType) + 0x9e3779b9 + (sigHash << 6) + (sigHash >> 2);
		}
		bool found = false;
		// the cache keys on top-level types only; element types (list()[int()]) need a fresh match
		bool usesSpecs = false;
		for (const auto &cand : ov->overloads)
			if (cand.type == ValueType::FUNCTION)
				for (const auto &p : static_cast<FunctionObject *>(cand.ref.get())->params)
					usesSpecs = usesSpecs || p.spec != nullptr;
		if (!usesSpecs && ov->signatureCache.count(sigHash)) {
			Value cachedTarget = ov->signatureCache[sigHash];
			if (cachedTarget.type == ValueType::FUNCTION) {
				function = static_cast<FunctionObject *>(cachedTarget.ref.get());
				found = true;
			} else if (cachedTarget.type == ValueType::NATIVE_FUNCTION) {
				nativeObj = static_cast<NativeFunctionObject *>(cachedTarget.ref.get());
				found = true;
			}
		}
		if (!found) {
			FunctionObject *bestFunc = nullptr;
			NativeFunctionObject *bestNative = nullptr;
			int bestScore = -1;
			bool tied = false;
			bool valueDependent = false; // a float for an `int` parameter fits by value (1.0 yes, 1.5 no): not cacheable by type
			for (int i = (int)ov->overloads.size() - 1; i >= 0; i--) {
				Value candVal = ov->overloads[i];
				if (candVal.type == ValueType::FUNCTION) {
					auto *candidate =
						static_cast<FunctionObject *>(candVal.ref.get());
					size_t minArgs = 0;
					bool isVariadic = false;
					for (const auto &p : candidate->params) {
						if (p.isVariadic || p.isKwargs)
							isVariadic = true;
						else if (p.defaultValue == nullptr && p.defaultChunk == nullptr) // a compiled file (.ymc, .yb) keeps the default as a chunk only
							minArgs++;
					}
					// a keyword pack (`x = 1`, `**d`) counts once on the stack but binds one parameter per entry
					int effArgs = argCount;
					for (int i2 = 0; i2 < argCount; i2++) {
						const Value &pa = stack[stack.size() - argCount + i2];
						if (isKwPack(pa)) {
							effArgs += (int)static_cast<PairedObject *>(pa.ref.get())->pairs.size() - 1;
							valueDependent = true; // the keyword names are not part of the cache key
						}
					}
					if (effArgs < (int)minArgs && !isVariadic)
						continue;
					if (!isVariadic && effArgs > (int)candidate->params.size())
						continue;
					bool typesMatch = true;
					int currentScore = 0;
					size_t paramIdx = 0;
					auto fitsParam = [&](const ParamSpec &p, const Value &argVal) {
						ValueType checkType = argVal.type;
						if (argVal.type == ValueType::REFERENCE && argVal.get_ptr_safe() != nullptr) {
							checkType = argVal.get_ptr_safe()->type;
						}
						if (p.spec && !valueFitsType(argVal, *p.spec))
							return false;
						int fit = enumSlot(p, argVal) ? 6 : typeFitScore(p.type, checkType); // 6: fits by value, below an exact class match
						if (fit < 9 && p.spec && !p.spec->alts.empty() && valueFitsTypeExact(argVal.type == ValueType::REFERENCE && argVal.get_ptr_safe() ? *argVal.get_ptr_safe() : argVal, *p.spec))
							fit = 9; // a union with the argument's own type: just below a single exact type (1000 - distance >= 902), above a conversion
						if (fit < 0 && p.type == ValueType::INT && checkType == ValueType::FLOAT && argVal.type == ValueType::FLOAT) {
							valueDependent = true;
							Value probe = argVal; // a whole float converts for `int`, as in a direct call
							if (coerceToType(probe, ValueType::INT))
								fit = 4;
						}
						if (fit < 0)
							return false;
						currentScore += fit * 100 - (fit == 10 ? fitDistance(p, argVal) : 0);
						return true;
					};
					for (int argIdx = 0; argIdx < argCount && typesMatch; argIdx++) {
						const Value &argVal = stack[stack.size() - argCount + argIdx];
						if (isKwPack(argVal)) {
							for (const auto &entry : static_cast<PairedObject *>(argVal.ref.get())->pairs) {
								const ParamSpec *named = nullptr;
								for (const auto &q : candidate->params)
									if (!q.isKwargs && !q.isVariadic && q.name == entry.first.asString())
										named = &q;
								if (named && !fitsParam(*named, entry.second)) {
									typesMatch = false;
									break;
								}
							}
							continue;
						}
						if (paramIdx >= candidate->params.size()) {
							if (!isVariadic) {
								typesMatch = false;
								break;
							}
							currentScore++;
							break;
						}
						const ParamSpec &p = candidate->params[paramIdx];
						if (p.isVariadic || p.isKwargs)
							break;
						if (!fitsParam(p, argVal)) {
							typesMatch = false;
							break;
						}
						paramIdx++;
					}
					if (typesMatch && currentScore > bestScore) {
						bestScore = currentScore;
						bestFunc = candidate;
						bestNative = nullptr;
						tied = false;
					} else if (typesMatch && currentScore == bestScore && bestFunc) {
						tied = true;
					}
				} else if (candVal.type == ValueType::NATIVE_FUNCTION) {
					if (0 > bestScore) {
						bestScore = 0;
						bestFunc = nullptr;
						bestNative = static_cast<NativeFunctionObject *>(candVal.ref.get());
					}
				}
			}
			if (tied)
				throw TypeError("Ambiguous call: more than one overload of '" + bestFunc->name + "' fits these arguments equally well", line, col);
			if (bestFunc) {
				function = bestFunc;
				found = true;
				Value cachedTarget;
				cachedTarget.type = ValueType::FUNCTION;
				cachedTarget.ref = std::shared_ptr<HeapObject>(bestFunc, [](HeapObject *) {});
				if (!valueDependent)
					ov->signatureCache[sigHash] = cachedTarget;
			} else if (bestNative) {
				nativeObj = bestNative;
				found = true;
				Value cachedTarget;
				cachedTarget.type = ValueType::NATIVE_FUNCTION;
				cachedTarget.ref = std::shared_ptr<HeapObject>(bestNative, [](HeapObject *) {});
				ov->signatureCache[sigHash] = cachedTarget;
			}
			if (!found)
				throw TypeError(
					"No matching overload found with provided arguments", line,
					col);
		}
	} else
		throw NotCallableError("Object is not callable: " + (callee.type == ValueType::NONE ? std::string("None") : std::string(typeName(callee.type)) + "()"), line, col);
	if (nativeObj) {
		vector<Value> args(stack.end() - argCount, stack.end());
		stack.erase(stack.end() - argCount, stack.end());
		stack.push_back(nativeObj->func(args, line, col));
		return;
	}
	{ // common call: positional arguments that already fit; bind them where they lie on the stack
		const auto &params = function->params;
		const size_t base = stack.size() - argCount;
		// a method read off its class (`let h = T.get`) and called as h(t): no `obj` was passed (see below)
		bool fast = !function->isCached && function->captureSlots == 0 && (size_t)argCount == params.size() && (!function->owner || argCount < 2 || stack[base + 1].type == ValueType::CLASS);
		for (size_t i = 0; fast && i < params.size(); i++) {
			const ParamSpec &p = params[i];
			const Value &a = stack[base + i];
			if (p.isVariadic || p.isKwargs || (p.spec && !paramFits(p, a)) || p.mode == CopyMode::DEEP || isKwPack(a) ||
				 a.type == ValueType::OMIT_MARKER || (p.type != ValueType::NOTYPE && a.type != p.type))
				fast = false;
		}
		if (fast) {
			for (size_t i = 0; i < params.size(); i++) {
				Value &a = stack[base + i];
				const ParamSpec &p = params[i];
				if (p.mode == CopyMode::SHALLOW && a.ref && !function->keepArgFlags && !(p.isConst && isModuleValue(a)) && !readInPlace(p, a)) { // a module goes to a const parameter as it is (a write through it raises)
					a = shallowCopy(a); // a no-op for anything but list/set/tuple/dict
					if (a.type == ValueType::INSTANCE && !(i == 0 && (function->owner || p.name == "self")))
						bindCopyHook(a, line, col); // a plain argument runs __copy__ (ruling 3); the receiver is not copied
				}
				if (p.isConst) {
					a.isConst = true;
					if (a.type == ValueType::REFERENCE)
						a.frozen = false;
				} else if (a.type != ValueType::REFERENCE && a.type != ValueType::INSTANCE && !(function->owner && i == 0) && !function->keepArgFlags)
					a.isConst = false; // see inlineCall: const does not travel by value
				if (p.type != ValueType::NOTYPE)
					a.isLocked = true;
			}
			if (frame)
				frame->ip = ip;
			CallFrame nf;
			nf.function = function;
			nf.ip = function->chunk->code.data();
			nf.basePointer = (int)base;
			if (anyModuleLoaded)
				switchGlobals(*this, function, nf);
			frames.push_back(std::move(nf));
			frame = &frames.back();
			ip = frame->ip;
			return;
		}
	}
	vector<Value> providedArgs;
	providedArgs.resize(argCount);
	for (int i = argCount - 1; i >= 0; i--)
		providedArgs[i] = pop();
	// Debugging: Verify we have params
	// std::cout << "DEBUG: Call " << argCount << " args. Func expects " <<
	// function->params.size() << "\n";
	// `h = T.get` then `h(t)`: the first argument is `self`, `obj` is its class
	if (function->owner && !providedArgs.empty()) {
		const Value *self = &providedArgs[0];
		if (self->type == ValueType::REFERENCE && self->get_ptr_safe())
			self = self->get_ptr_safe();
		if (self->type == ValueType::INSTANCE && (providedArgs.size() < 2 || providedArgs[1].type != ValueType::CLASS)) {
			Value cls;
			cls.type = ValueType::CLASS;
			cls.ref = std::shared_ptr<HeapObject>(static_cast<InstanceObject *>(self->ref.get())->klass, [](HeapObject *) {});
			providedArgs.insert(providedArgs.begin() + 1, cls);
			argCount++;
		}
	}
	vector<Value> finalArgs;
	finalArgs.resize(function->params.size());
	size_t argIndex = 0;
	std::unordered_set<std::string> usedKeys; // keyword names that bound a parameter or went into **kwargs
	// look up a keyword argument by name (keywords arrive as PAIRED values)
	auto findKeyword = [&](const std::string &name) -> Value * {
		for (auto &pa : providedArgs) {
			if (!isKwPack(pa))
				continue;
			for (auto &entry : static_cast<PairedObject *>(pa.ref.get())->pairs)
				if (entry.first.asString() == name)
					return &entry.second;
		}
		return nullptr;
	};
	// apply the copy mode to a bound argument; `$` always copies (even if the caller passed `@arg`)
	auto applyMode = [&](Value v, const ParamSpec &p) {
		if (readInPlace(p, v))
			return v; // D159: the body only reads it, no copy
		if (p.mode == CopyMode::DEEP) {
			if (v.type == ValueType::REFERENCE) {
				Value *t = v.get_ptr_safe();
				v = t ? *t : Value::NoType();
			}
			CloneDunderScope cloneScope;
			Value copy = deepCopy(v);
			if (copy.type == ValueType::BIGINT || (!copy.ref && (copy.type == ValueType::INT || copy.type == ValueType::FLOAT || copy.type == ValueType::BOOL)))
				copy.isConst = copy.isLocked = false; // a number is its own copy: `$b` must not stay const because the argument was
			return copy;
		}
		if (p.mode == CopyMode::SHALLOW && !function->keepArgFlags && !(p.isConst && isModuleValue(v))) {
			if (v.type == ValueType::INSTANCE && p.name != "self" && p.name != "obj") // the implicit receiver parameters of a method are not bindings
				bindCopyHook(v, line, col, 1); // a plain argument runs __copy__ (ruling 3); the copy of v held by this call does not count as an owner
			Value copy = shallowCopy(v);
			if (p.spec && !p.spec->args.empty() && copy.type == v.type && copy.ref != v.ref) { // the copy starts with the type of its source: enforceType then has nothing to do when that is the declared one
				if (v.type == ValueType::LIST)
					static_cast<ListObject *>(copy.ref.get())->elemSpec = static_cast<ListObject *>(v.ref.get())->elemSpec;
				else if (v.type == ValueType::DICT)
					static_cast<DictObject *>(copy.ref.get())->elemSpec = static_cast<DictObject *>(v.ref.get())->elemSpec;
			}
			return copy;
		}
		return v;
	};
	auto typeMismatch = [&](const ParamSpec &p, const Value &v) {
		ValueType got = v.type == ValueType::REFERENCE && v.get_ptr_safe() ? v.get_ptr_safe()->type : v.type;
		return TypeError("Type mismatch for '" + p.name + "': expected " + (p.spec && !p.spec->className.empty() ? p.spec->str() : typeSpecName(p.type)) + ", got " + typeSpecName(got), line, col);
	};
	// *args / **kwargs elements are checked one by one
	auto checkElement = [&](Value &v, const ParamSpec &p) {
		if (p.spec)
			enforceType(v, p.spec, "'" + p.name + "'", line, col);
		else if (!coerceToType(v, p.type))
			throw typeMismatch(p, v);
	};
	// methods carry the implicit `self` and `obj`; the messages count only what the caller writes
	const size_t implicitParams = function->params.size() >= 2 && function->params[0].name == "self" && function->params[1].name == "obj" ? 2 : 0;
	{ // keywords first: a repeated one, or one that names no parameter, is reported before anything is bound
		bool hasKwargs = false;
		for (const auto &p : function->params)
			hasKwargs |= p.isKwargs;
		std::unordered_set<std::string> seen;
		for (auto &pa : providedArgs) {
			if (!isKwPack(pa))
				continue;
			for (const auto &entry : static_cast<PairedObject *>(pa.ref.get())->pairs) {
				const std::string kn = entry.first.asString();
				if (!seen.insert(kn).second)
					throw TooManyArgumentsError("Argument '" + kn + "' given twice", line, col);
				bool known = hasKwargs;
				for (const auto &p : function->params)
					known |= !p.isKwargs && !p.isVariadic && p.name == kn;
				if (!known)
					throw UnknownArgumentError("Unknown keyword argument '" + kn + "' for '" + lambdaName(function) + "'", line, col);
			}
		}
	}
	{ // too many positional arguments is reported before any argument's type
		bool open = false;
		size_t positional = 0;
		for (const auto &p : function->params)
			open |= p.isVariadic || p.isKwargs;
		for (auto &pa : providedArgs)
			positional += !isKwPack(pa);
		if (!open && positional > function->params.size())
			throw TooManyArgumentsError("Too many arguments: '" + lambdaName(function) + "' takes " + std::to_string(function->params.size() - implicitParams) + " but " + std::to_string(argCount - implicitParams) + " were given", line, col);
	}
	for (size_t i = 0; i < function->params.size(); i++) {
		const ParamSpec &p = function->params[i];
		Value argVal = Value::None();
		if (p.isKwargs) {
			if (argIndex < providedArgs.size() && !isKwPack(providedArgs[argIndex]))
				throw TooManyArgumentsError("Too many positional arguments: '" + lambdaName(function) + "' takes " + std::to_string(i - implicitParams) + " but " + std::to_string(argCount - implicitParams) + " were given", line, col);
			auto dict = std::make_shared<DictObject>();
			for (auto &pa : providedArgs) {
				if (!isKwPack(pa))
					continue;
				for (const auto &entry : static_cast<PairedObject *>(pa.ref.get())->pairs) {
					if (usedKeys.count(entry.first.asString()))
						continue; // already bound a named parameter
					Value key = entry.first;
					Value val = entry.second;
					if (p.mode == CopyMode::DEEP) {
						key = deepCopy(key);
						val = deepCopy(val);
					}
					checkElement(val, p);
					if (!p.isConst && val.type != ValueType::REFERENCE && val.type != ValueType::INSTANCE)
						val.isConst = false;
					dictSlot(dict->items, key) = val;
					usedKeys.insert(entry.first.asString());
				}
			}
			argVal = Value::Dict(dict->items);
			if (p.isConst)
				argVal.isConst = true;
			finalArgs[i] = argVal;
			continue;
		} else if (p.isVariadic) {
			vector<Value> tupleItems;
			while (argIndex < providedArgs.size()) {
				if (isKwPack(providedArgs[argIndex]))
					break;
				Value v = providedArgs[argIndex];
				if (p.mode == CopyMode::DEEP)
					v = applyMode(v, p);
				checkElement(v, p);
				if (!p.isConst && v.type != ValueType::REFERENCE && v.type != ValueType::INSTANCE)
					v.isConst = false; // const does not travel by value
				tupleItems.push_back(v);
				argIndex++;
			}
			argVal = Value::Tuple(tupleItems);
			if (p.isConst)
				argVal.isConst = true;
			finalArgs[i] = argVal;
			continue;
		} else {
			bool foundValue = false;
			if (argIndex < providedArgs.size() &&
				 !isKwPack(providedArgs[argIndex])) {
				if (providedArgs[argIndex].type == ValueType::OMIT_MARKER) {
					if (p.defaultChunk != nullptr) {
						argVal = executeDefault(p.defaultChunk,
							line, std::vector<Value>(finalArgs.begin(), finalArgs.begin() + i));
						foundValue = true;
					} else
						throw MissingArgumentError(
							"Argument '" + p.name + "' cannot be omitted.", line,
							col);
				} else {
					argVal = applyMode(providedArgs[argIndex], p);
					foundValue = true;
				}
				argIndex++;
				if (findKeyword(p.name))
					throw TooManyArgumentsError("Argument '" + p.name + "' given twice (by position and by keyword)", line, col);
			}
			if (!foundValue) {
				if (Value *kw = findKeyword(p.name)) {
					usedKeys.insert(p.name);
					if (kw->type != ValueType::OMIT_MARKER) { // `name = omit` means the default, like a positional omit
						argVal = applyMode(*kw, p);
						foundValue = true;
					} else if (!p.defaultChunk)
						throw MissingArgumentError("Argument '" + p.name + "' cannot be omitted.", line, col);
				}
			}
			if (!foundValue) {
				if (p.defaultChunk != nullptr)
					argVal = executeDefault(p.defaultChunk, line, std::vector<Value>(finalArgs.begin(), finalArgs.begin() + i));
				else
				{
					MissingArgumentError err("Missing required argument '" + p.name + "'", line, col);
					if (function && function->owner && i == 1 && p.name == "obj")
						err.help("a method taken from a class (`let h = A.f`) cannot be called alone; call it as A.f(...) or on an object");
					throw err;
				}
			}
			if (!enumSlot(p, argVal) && !(p.type == ValueType::FIXED && p.spec) && !coerceToType(argVal, p.type))
				throw typeMismatch(p, argVal);
		}
		bool specConst = false;
		if (p.spec && argVal.type != ValueType::OMIT_MARKER) {
			const TypeSpec *alt = nullptr;
			if (readInPlace(p, argVal) || (p.readOnly && isModuleValue(argVal) && typeStays(p, argVal)))
				checkFitOnly(argVal, p.spec, "'" + p.name + "'", line, col); // the caller's own object: validate, attach nothing
			else
				alt = enforceType(argVal, p.spec, "'" + p.name + "'", line, col);
			// an `@` argument always passes the reference, whether or not the parameter is typed (owner ruling 2026-12-15, F4)
			if (alt && alt->isConst) {
				argVal.isConst = true;
				specConst = true;
			}
		}
		if (p.isConst) {
			argVal.isConst = true;
			if (argVal.type == ValueType::REFERENCE)
				argVal.frozen = false; // const by itself: it cannot be pointed elsewhere
		} else if (!specConst && argVal.type != ValueType::REFERENCE && argVal.type != ValueType::INSTANCE && !(function->owner && i == 0) && !function->keepArgFlags)
			argVal.isConst = false; // see inlineCall: const does not travel by value
		if (p.type != ValueType::NOTYPE)
			argVal.isLocked = true;
		if (argVal.type == ValueType::REFERENCE)
			argVal.fw = p.type == ValueType::BIGINT ? FW_REF_BIGINT : 0;
		finalArgs[i] = argVal;
	}
	// leftovers: extra positional values, or keywords that matched nothing
	if (argIndex < providedArgs.size() && !isKwPack(providedArgs[argIndex]))
		throw TooManyArgumentsError("Too many arguments: '" + lambdaName(function) + "' takes " + std::to_string(function->params.size() - implicitParams) + " but " + std::to_string(argCount - implicitParams) + " were given", line, col);
	for (auto &pa : providedArgs)
		if (isKwPack(pa))
			for (const auto &entry : static_cast<PairedObject *>(pa.ref.get())->pairs)
				if (!usedKeys.count(entry.first.asString()))
					throw UnknownArgumentError("Unknown keyword argument '" + entry.first.asString() + "' for '" + lambdaName(function) + "'", line, col);
	if (function->isCached) {
		if (finalArgs.size() == 1) {
			if (function->singleArgCache.count(finalArgs[0])) {
				stack.push_back(function->singleArgCache[finalArgs[0]]);
				return;
			}
		} else {
			if (function->cache.count(finalArgs)) {
				stack.push_back(function->cache[finalArgs]);
				return;
			}
		}
	}
	if (frame)
		frame->ip = ip;
	CallFrame newFrame;
	newFrame.function = function;
	newFrame.ip = function->chunk->code.data();
	newFrame.basePointer = (int)stack.size();
	if (function->isCached) {
		if (finalArgs.size() == 1) {
			newFrame.singleCacheKey = finalArgs[0];
		} else {
			newFrame.cacheKey = finalArgs;
		}
	}
	for (const auto &v : finalArgs)
		stack.push_back(v);
	if (function->captured.size() != (size_t)function->captureSlots) // a damaged .ymc: the body was verified with that many captured locals on the stack
		throw InternalError("function '" + function->name + "' needs " + std::to_string(function->captureSlots) + " captured values and has " + std::to_string(function->captured.size()), line, col);
	for (const auto &v : function->captured)
		stack.push_back(v);
	if (anyModuleLoaded)
		switchGlobals(*this, function, newFrame);
	frames.push_back(newFrame);
	frame = &frames.back();
	ip = frame->ip;
	}

Value VM::prepareIterable(Value collection, int line, int col, bool ownKeys) {
		if (collection.type == ValueType::LIST ||
			 collection.type == ValueType::BYTES ||
			 collection.type == ValueType::SET ||
			 collection.type == ValueType::TUPLE ||
			 collection.type == ValueType::STRING ||
			 collection.type == ValueType::VECTOR ||
			 collection.type == ValueType::RANGE) {
			return collection;
		}
		if (collection.type == ValueType::REFERENCE) {
			return *(collection.get_ptr_safe());
		}
		if (collection.type == ValueType::FILE) // `for line in f`
			return fileLines(static_cast<FileObject *>(collection.ref.get()), line, col);
		auto list = std::make_shared<ListObject>();
		if (collection.type == ValueType::DICT) {
			auto *dict = static_cast<DictObject *>(collection.ref.get());
			for (const auto &pair : dict->items)
				list->elements.push_back(ownKeys ? dictKeyOut(pair.first) : pair.first);
		} else
			throw TypeError("Object is not iterable", line, col);
		return Value::List(list->elements);
	}

std::pair<bool, Value> tryCastDunder(Value v, const std::string &dunderName, int l, int c, std::shared_ptr<Env> globals, std::function<Value(MethodCallExpr *)> methodResolver, std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> importResolver) {
	while (v.type == ValueType::REFERENCE) {
		if (!v.get_ptr_safe())
			throw RuntimeError("Attempted to dereference a null pointer!", l, c);
		v = *(v.get_ptr_safe());
	}

	if (v.type == ValueType::INSTANCE) {
		auto *inst = static_cast<InstanceObject *>(v.ref.get());
		ClassObject *cls = inst->klass;
		ClassObject::MethodInfo *dunderMethod = nullptr;

		for (auto *ancestor : cls->mro) {
			if (ancestor->methods.count(dunderName)) {
				dunderMethod = &ancestor->methods[dunderName];
				break;
			}
		}

		if (dunderMethod) {
			Value classObjVal;
			classObjVal.type = ValueType::CLASS;
			classObjVal.ref = std::shared_ptr<HeapObject>(cls, [](HeapObject *) {});

			if (dunderMethod->func.type == ValueType::NATIVE_FUNCTION) {
				auto *nat = static_cast<NativeFunctionObject *>(dunderMethod->func.ref.get());
				std::vector<Value> args = {v, classObjVal};
				return {true, nat->func(args, l, c)};
			} else {
				const Value args[] = {v, classObjVal};
				return {true, callNested(globals, methodResolver, importResolver, dunderMethod->func, args, 2, l, c)};
			}
		}
	}
	return {false, v};
}

// lexicographic order: skip equal elements, decide at the first different one with ONE call of less
// (asking less(x, y) and less(y, x) at every level of nested lists costs 2^depth)
template <class Less>
static bool lessSeq(const std::vector<Value> &a, const std::vector<Value> &b, Less less) {
	size_t n = std::min(a.size(), b.size());
	for (size_t i = 0; i < n; i++) {
		const Value &x = a[i], &y = b[i];
		if ((x.type == ValueType::LIST || x.type == ValueType::TUPLE) && x.type == y.type) { // nested sequences: one call, not two
			if (x.strictEquals(y))
				continue;
			return less(x, y);
		}
		if (less(x, y))
			return true;
		if (less(y, x))
			return false;
	}
	return a.size() < b.size();
}
static std::string opTypeName(const Value &v);
static int numCompare(const Value &a, const Value &b);
bool lessValue(const Value &a, const Value &b, const std::shared_ptr<Env> &globals, const std::function<Value(MethodCallExpr *)> &methodResolver, const std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> &importResolver) {
	// the two common cases first: no nesting guard, no reference or dunder lookups
	if (a.type == ValueType::INT && b.type == ValueType::INT)
		return a.iVal < b.iVal;
	if (a.type == ValueType::STRING && b.type == ValueType::STRING && a.ref && b.ref)
		return static_cast<StringObject *>(a.ref.get())->value < static_cast<StringObject *>(b.ref.get())->value;
	NestGuard nestGuard;
	if (a.type == ValueType::REFERENCE) {
		if (b.type == ValueType::REFERENCE) {
			return lessValue(*(a.get_ptr_safe()), *(b.get_ptr_safe()), globals, methodResolver, importResolver);
		} else {
			return lessValue(*(a.get_ptr_safe()), b, globals, methodResolver, importResolver);
		}
	} else if (b.type == ValueType::REFERENCE) {
		return lessValue(a, *(b.get_ptr_safe()), globals, methodResolver, importResolver);
	}
	if (a.type == ValueType::INSTANCE) {
		auto *instA = static_cast<InstanceObject *>(a.ref.get());
		ClassObject *clsA = instA->klass;
		ClassObject::MethodInfo *lessMethod = nullptr;

		for (auto *ancestor : clsA->mro) {
			if (ancestor->methods.count("__less__")) {
				lessMethod = &ancestor->methods["__less__"];
				break;
			}
		}

		if (lessMethod) {
			Value classObjVal;
			classObjVal.type = ValueType::CLASS;
			classObjVal.ref = std::shared_ptr<HeapObject>(clsA, [](HeapObject *) {});

			// PATH A: Native C++ Dunder
			if (lessMethod->func.type == ValueType::NATIVE_FUNCTION) {
				auto *nat = static_cast<NativeFunctionObject *>(lessMethod->func.ref.get());
				std::vector<Value> args = {a, classObjVal, b};
				return nat->func(args, 0, 0).isTruthy();
			}
			// PATH B: y-- Bytecode Dunder (Temp VM)
			else {
				const Value args[] = {a, classObjVal, b};
				return callNested(globals, methodResolver, importResolver, lessMethod->func, args, 3, 0, 0).isTruthy();
			}
		}
	}
	if (a.type == ValueType::FIXED || b.type == ValueType::FIXED) { // exact across kinds and against plain numbers
		auto num = [](const Value &v) { return v.isNumber() || v.type == ValueType::FIXED || v.type == ValueType::BOOL; };
		if (!num(a) || !num(b))
			throw TypeError("Cannot order " + opTypeName(a) + " and " + opTypeName(b), 0, 0);
		return EvaluateConstBinary(TokenType::LT, a, b).bVal;
	}
	if (a.type != b.type) {
		bool aIsNum = (a.type == ValueType::INT || a.type == ValueType::FLOAT || a.type == ValueType::BIGINT || a.type == ValueType::BOOL);
		bool bIsNum = (b.type == ValueType::INT || b.type == ValueType::FLOAT || b.type == ValueType::BIGINT || b.type == ValueType::BOOL);
		if (aIsNum && bIsNum) {
			if (a.type == ValueType::FLOAT || b.type == ValueType::FLOAT) {
				return numCompare(a, b) == -1;
			}
			BigIntObject tempA(0), tempB(0);
			BigIntObject *ba = (a.type == ValueType::BIGINT) ? static_cast<BigIntObject *>(a.ref.get()) : &(tempA = BigIntObject(a.asInt()));
			BigIntObject *bb = (b.type == ValueType::BIGINT) ? static_cast<BigIntObject *>(b.ref.get()) : &(tempB = BigIntObject(b.asInt()));
			return *ba < *bb;
		}
		throw TypeError("Cannot order " + opTypeName(a) + " and " + opTypeName(b), 0, 0); // as `1 < "a"` does
	}
	switch (a.type) {
	case ValueType::INT:
		return a.asInt() < b.asInt();
	case ValueType::FLOAT:
		return a.asFloat() < b.asFloat();
	case ValueType::STRING:
		return a.asString() < b.asString();
	case ValueType::BOOL:
		return a.asBool() < b.asBool();
	case ValueType::BIGINT: {
		auto *b1 = static_cast<BigIntObject *>(a.ref.get());
		auto *b2 = static_cast<BigIntObject *>(b.ref.get());
		return *b1 < *b2;
	}
	case ValueType::TUPLE: {
		auto *t1 = static_cast<TupleObject *>(a.ref.get());
		auto *t2 = static_cast<TupleObject *>(b.ref.get());
		return lessSeq(t1->elements, t2->elements, [&](const Value &x, const Value &y) { return lessValue(x, y, globals, methodResolver, importResolver); });
	}
	case ValueType::VECTOR: {
		auto *v1 = static_cast<VectorObject *>(a.ref.get());
		auto *v2 = static_cast<VectorObject *>(b.ref.get());
		bool hasFloat = false;
		for (const auto &val : v1->elements)
			if (val.type == ValueType::FLOAT)
				hasFloat = true;
		for (const auto &val : v2->elements)
			if (val.type == ValueType::FLOAT)
				hasFloat = true;
		if (hasFloat) {
			double mag1 = 0.0, mag2 = 0.0;
			for (const auto &val : v1->elements) {
				double v = val.asFloat();
				mag1 += (v * v);
			}
			for (const auto &val : v2->elements) {
				double v = val.asFloat();
				mag2 += (v * v);
			}
			return mag1 < mag2;
		} else {
			Value mag1 = Value::Int(0);
			for (const auto &val : v1->elements) {
				Value sq = BigIntObject::mul(val, val);
				mag1 = BigIntObject::add(mag1, sq);
			}
			Value mag2 = Value::Int(0);
			for (const auto &val : v2->elements) {
				Value sq = BigIntObject::mul(val, val);
				mag2 = BigIntObject::add(mag2, sq);
			}
			return lessValue(mag1, mag2, globals, methodResolver, importResolver);
		}
	}
	case ValueType::BYTES:
		return bytesOf(a) < bytesOf(b); // byte by byte, a prefix is smaller
	case ValueType::LIST: {
		auto *l1 = static_cast<ListObject *>(a.ref.get());
		auto *l2 = static_cast<ListObject *>(b.ref.get());
		return lessSeq(l1->elements, l2->elements, [&](const Value &x, const Value &y) { return lessValue(x, y, globals, methodResolver, importResolver); });
	}
	case ValueType::INSTANCE:
		throw TypeError("Cannot order " + static_cast<InstanceObject *>(a.ref.get())->klass->name + " objects: the class defines no __less__ or __greater__", 0, 0);
	default:
		return false;
	}
}

// y-- name of a value's type, for error messages
static std::string opTypeName(const Value &v) {
	switch (v.type) {
	case ValueType::INT: return "int()";
	case ValueType::FIXED: return std::string(fwName(fwKind(v))) + "()";
	case ValueType::BIGINT: return "bigint()";
	case ValueType::FLOAT: return "float()";
	case ValueType::BOOL: return "bool()";
	case ValueType::STRING: return "string()";
	case ValueType::LIST: return "list()";
	case ValueType::BYTES: return "bytes()";
	case ValueType::DICT: return "dict()";
	case ValueType::SET: return "set()";
	case ValueType::TUPLE: return "tuple()";
	case ValueType::RANGE: return "range()";
	case ValueType::VECTOR: return "vector()";
	case ValueType::NONE: return "None";
	case ValueType::NOTYPE: return "NoType";
	case ValueType::INSTANCE: return "object()";
	case ValueType::FUNCTION: case ValueType::NATIVE_FUNCTION: return "function";
	default: return "this type";
	}
}

[[noreturn]] void throwOperandError(const std::string &what, const Value &a, const Value &b) {
	throw OperandTypeError("Unsupported operand types for " + what + ": " + opTypeName(a) + " and " + opTypeName(b));
}

[[noreturn]] void throwOpError(const std::runtime_error &e, int line, int col) {
	if (dynamic_cast<const OperandTypeError *>(&e))
		throw TypeError(e.what(), line, col);
	std::string msg = e.what();
	if (msg.find("zero") != std::string::npos)
		throw DivisionByZeroError(msg, line, col);
	if (msg.find("Memory") != std::string::npos || msg.find("too large") != std::string::npos)
		throw MemoryError(msg, line, col);
	throw ValueError(msg, line, col);
}

// peek at the OP_CATCH chain a handler jumps to (OP_CATCH n types.. OP_JUMP_IF_FALSE hi lo ... OP_POP, next OP_CATCH ...)
bool warningCaught(const LangError &w) {
	Value err = errorInstance(w);
	for (VM *vm : taskCtx().activeVMs)
		for (const CallFrame &f : vm->frames)
			for (const ExceptionHandler &h : f.handlerStack) {
				if (!h.chunk || h.catchAddress < 0)
					continue;
				const uint8_t *p = h.chunk->code.data() + h.catchAddress;
				while (*p == (uint8_t)OpCode::OP_CATCH || (*p == (uint8_t)OpCode::OP_WIDE && p[2] == (uint8_t)OpCode::OP_CATCH)) {
					size_t hi = 0;
					if (*p == (uint8_t)OpCode::OP_WIDE) {
						hi = (size_t)p[1] << 8;
						p += 2;
					}
					int n = p[1];
					for (int i = 0; i < n; i++)
						if (errorValueMatches(err, h.chunk->constants[hi | p[2 + i]].asString()))
							return true;
					p += 2 + n; // now at OP_JUMP_IF_FALSE
					p += 3 + ((p[1] << 8) | p[2]) + 1; // its target is the OP_POP before the next catch
				}
			}
	return false;
}

void printWarning(const LangError &w0) {
	if (warningCaught(w0))
		throw w0;
	LangError w = w0;
	if (w.line == 0 && g_hot.warnLine > 0) { // a warning raised below the VM loop: the position of the operation that ran
		w.line = g_hot.warnLine;
		w.col = g_hot.warnCol;
	}
	// ruling 13 (2026-12-14): every run-time warning goes through the diagnostic renderer on stderr, like `throw Warning`
	std::cout.flush();
	renderDiagnostic(std::cerr, toDiagnostic(w, true), diagSourceText, diagSourceName);
}

void checkRangeBounds(const Value &a, const Value &b, const Value &c, int line, int col) {
	for (const Value *v : {&a, &b, &c}) {
		if (v->type != ValueType::INT && v->type != ValueType::FLOAT && v->type != ValueType::BOOL && v->type != ValueType::BIGINT)
			throw TypeError("range bounds must be numbers, got " + std::string(typeName(v->type)) + "()", line, col);
		// doubles hold integers exactly only up to 2**53; beyond it a range would skip values or wrap at INT64_MAX
		if (v->type == ValueType::BIGINT || (v->type == ValueType::INT && (v->iVal > (1LL << 53) || v->iVal < -(1LL << 53))))
			throw OverflowError("range bound is too large (limit 2**53)", line, col);
	}
}

long long rangeLength(const RangeObject *r) {
	if (r->step == 0)
		return 0;
	double s = r->start;
	if (!r->startInclusive)
		s += r->step;
	long long count = 0;
	if (r->step > 0 && r->end > s)
		count = r->endInclusive ? (long long)floor((r->end - s) / r->step) + 1 : (long long)ceil((r->end - s) / r->step);
	else if (r->step < 0 && r->end < s)
		count = r->endInclusive ? (long long)floor((s - r->end) / -r->step) + 1 : (long long)ceil((s - r->end) / -r->step);
	else if (r->endInclusive && r->end == s)
		count = 1;
	return count < 0 ? 0 : count;
}

// < <= > >= between unrelated types (a string and a number, None and a list ...) is an error, not "false"
void requireOrderable(const Value &a0, const Value &b0, int line, int col) {
	const Value &a = a0.type == ValueType::REFERENCE && a0.get_ptr_safe() ? *a0.get_ptr_safe() : a0;
	const Value &b = b0.type == ValueType::REFERENCE && b0.get_ptr_safe() ? *b0.get_ptr_safe() : b0;
	if (a.type == b.type || a.type == ValueType::INSTANCE || b.type == ValueType::INSTANCE)
		return;
	auto numeric = [](const Value &v) { return v.isNumber() || v.type == ValueType::BOOL || v.type == ValueType::FIXED; };
	if (numeric(a) && numeric(b))
		return;
	throw TypeError("Cannot order " + opTypeName(a) + " and " + opTypeName(b), line, col);
}

// sets order by inclusion: mode 0 `<` proper subset, 1 `<=`, 2 `>`, 3 `>=`; false when the operands are not both sets
// the comparison operators order tuples by their FIRST element only; sorting and internal keys keep lessValue's full order
bool orderLess(const Value &a0, const Value &b0, const std::shared_ptr<Env> &globals, const std::function<Value(MethodCallExpr *)> &methodResolver, const std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> &importResolver) {
	const Value &a = a0.type == ValueType::REFERENCE && a0.get_ptr_safe() ? *a0.get_ptr_safe() : a0;
	const Value &b = b0.type == ValueType::REFERENCE && b0.get_ptr_safe() ? *b0.get_ptr_safe() : b0;
	if (a.type == ValueType::TUPLE && b.type == ValueType::TUPLE) {
		const auto &x = static_cast<TupleObject *>(a.ref.get())->elements;
		const auto &y = static_cast<TupleObject *>(b.ref.get())->elements;
		if (x.empty() || y.empty())
			return x.size() < y.size();
		NestGuard nestGuard;
		return orderLess(x[0], y[0], globals, methodResolver, importResolver);
	}
	return lessValue(a0, b0, globals, methodResolver, importResolver);
}
bool setOrder(const Value &a0, const Value &b0, int mode, bool &res) {
	const Value &a = a0.type == ValueType::REFERENCE && a0.get_ptr_safe() ? *a0.get_ptr_safe() : a0;
	const Value &b = b0.type == ValueType::REFERENCE && b0.get_ptr_safe() ? *b0.get_ptr_safe() : b0;
	if (a.type != ValueType::SET || b.type != ValueType::SET)
		return false;
	const auto &x = static_cast<SetObject *>(a.ref.get())->elements;
	const auto &y = static_cast<SetObject *>(b.ref.get())->elements;
	const auto &small = mode < 2 ? x : y;
	const auto &big = mode < 2 ? y : x;
	bool sub = small.size() <= big.size();
	for (auto it = small.begin(); sub && it != small.end(); ++it)
		sub = big.count(*it) > 0;
	res = sub && (mode == 0 || mode == 2 ? small.size() < big.size() : true);
	return true;
}

// -1 / 0 / 1, or 2 when unordered (nan); exact for BigInt
static int numCompare(const Value &a, const Value &b) {
	if (a.type == ValueType::INT && b.type == ValueType::INT)
		return a.iVal < b.iVal ? -1 : (a.iVal > b.iVal ? 1 : 0);
	if (a.type == ValueType::FLOAT || b.type == ValueType::FLOAT) {
		double x = a.asFloat(), y = b.asFloat();
		if (std::isnan(x) || std::isnan(y))
			return 2;
		if (a.type != b.type && x == y && std::isinf(x)) // an int too large for a double against the infinity it rounded to
			return (a.type == ValueType::FLOAT) == (x > 0) ? 1 : -1;
		if (x == y && std::isfinite(x) && (a.type != ValueType::FLOAT || b.type != ValueType::FLOAT)) { // an int beyond 2**53 rounded onto the float: compare exactly
			double f = a.type == ValueType::FLOAT ? x : y;
			Value fv = floorToInt(f); // f is whole here (it equals a rounded int)
			return a.type == ValueType::FLOAT ? numCompare(fv, b) : numCompare(a, fv);
		}
		return x < y ? -1 : (x > y ? 1 : 0);
	}
	BigIntObject tx(0), ty(0);
	const BigIntObject *bx = a.type == ValueType::BIGINT ? static_cast<BigIntObject *>(a.ref.get()) : &(tx = BigIntObject(a.asInt()));
	const BigIntObject *by = b.type == ValueType::BIGINT ? static_cast<BigIntObject *>(b.ref.get()) : &(ty = BigIntObject(b.asInt()));
	return *bx < *by ? -1 : (*by < *bx ? 1 : 0);
}

bool numExactEqual(const Value &a, const Value &b) { return numCompare(a, b) == 0; }
static bool isIntLike(const Value &v) { return v.type == ValueType::INT || v.type == ValueType::BIGINT; }

// floor of a float quotient as an int; one that does not fit 64 bits becomes a BigInt (like int(1e19)), inf and nan are errors
Value floorToInt(double q) {
	q = std::floor(q);
	if (std::isnan(q) || std::isinf(q))
		throw std::runtime_error("Floor division result is " + std::string(std::isnan(q) ? "nan" : q < 0 ? "-inf" : "inf") + ", which is not an int");
	if (q >= -9223372036854775808.0 && q < 9223372036854775808.0)
		return Value::Int((long long)q);
	std::ostringstream ss;
	ss << std::fixed << std::setprecision(0) << std::abs(q);
	return Value::BigInt((q < 0 ? "-" : "") + ss.str());
}

Value EvaluateConstBinaryAt(int line, int col, TokenType op, const Value &a, const Value &b) {
	struct Reset { // the position is only good while this operation runs
		~Reset() { g_hot.warnLine = g_hot.warnCol = 0; }
	} reset;
	g_hot.warnLine = line;
	g_hot.warnCol = col;
	return EvaluateConstBinary(op, a, b);
}
Value EvaluateConstBinary(TokenType op, const Value &a0, const Value &b0) {
	const Value *pa = &a0, *pb = &b0;
	// operands like `@a + 1`: operate on the referenced value, not the reference
	if (a0.type == ValueType::REFERENCE && a0.get_ptr_safe())
		return EvaluateConstBinary(op, *a0.get_ptr_safe(), b0);
	if (b0.type == ValueType::REFERENCE && b0.get_ptr_safe())
		return EvaluateConstBinary(op, a0, *b0.get_ptr_safe());
	// bool counts as the int 0 / 1 in arithmetic, bitwise and ordering ("a" + true stays text)
	Value ia, ib;
	if ((a0.type == ValueType::BOOL || b0.type == ValueType::BOOL) && op != TokenType::EQ && op != TokenType::NEQ &&
		 op != TokenType::STRICT_EQ && op != TokenType::STRICT_NEQ && op != TokenType::AND && op != TokenType::OR &&
		 !(op == TokenType::PLUS && (a0.type == ValueType::STRING || b0.type == ValueType::STRING))) {
		ia = a0.type == ValueType::BOOL ? Value::Int(a0.asBool() ? 1 : 0) : a0;
		ib = b0.type == ValueType::BOOL ? Value::Int(b0.asBool() ? 1 : 0) : b0;
		pa = &ia;
		pb = &ib;
	}
	const Value &a = *pa;
	const Value &b = *pb;
	if (a.type == ValueType::FIXED || b.type == ValueType::FIXED) { // fixed-width numbers: fixed.cpp
		Value r;
		if (fixedBinary(op, a, b, r))
			return r;
	}
	// sets: + and || union, - difference, && intersection, ^^ symmetric difference (all give a new set)
	if (a.type == ValueType::SET && b.type == ValueType::SET &&
		 (op == TokenType::PLUS || op == TokenType::MINUS || op == TokenType::BITWISE_OR || op == TokenType::BITWISE_AND || op == TokenType::BITWISE_XOR)) {
		const auto &x = static_cast<SetObject *>(a.ref.get())->elements;
		const auto &y = static_cast<SetObject *>(b.ref.get())->elements;
		ValueSet out;
		if (op == TokenType::PLUS || op == TokenType::BITWISE_OR) {
			out = x;
			out.insert(y.begin(), y.end());
		} else if (op == TokenType::MINUS) {
			for (const auto &v : x)
				if (!y.count(v))
					out.insert(v);
		} else if (op == TokenType::BITWISE_AND) {
			for (const auto &v : x)
				if (y.count(v))
					out.insert(v);
		} else {
			for (const auto &v : x)
				if (!y.count(v))
					out.insert(v);
			for (const auto &v : y)
				if (!x.count(v))
					out.insert(v);
		}
		return Value::Set(out);
	}
	if (op == TokenType::PLUS) {
		if (a.type == ValueType::TUPLE && b.type == ValueType::TUPLE) {
			const auto &x = static_cast<TupleObject *>(a.ref.get())->elements;
			const auto &y = static_cast<TupleObject *>(b.ref.get())->elements;
			std::vector<Value> out(x);
			out.insert(out.end(), y.begin(), y.end());
			return Value::Tuple(out);
		}
		if (a.type == ValueType::BYTES && b.type == ValueType::BYTES) {
			std::vector<uint8_t> out(bytesOf(a));
			out.insert(out.end(), bytesOf(b).begin(), bytesOf(b).end());
			return Value::Bytes(std::move(out));
		}
		if (a.type == ValueType::LIST && b.type == ValueType::LIST) {
			// new list; elements are shared like any other list copy
			const auto &x = static_cast<ListObject *>(a.ref.get())->elements;
			const auto &y = static_cast<ListObject *>(b.ref.get())->elements;
			std::vector<Value> out;
			out.reserve(x.size() + y.size());
			out.insert(out.end(), x.begin(), x.end());
			out.insert(out.end(), y.begin(), y.end());
			return Value::List(out);
		}
		if (a.type == ValueType::INT && b.type == ValueType::INT) {
			long long res = wrapAdd(a.iVal, b.iVal);
			bool overflow = ((a.iVal ^ res) & (b.iVal ^ res)) < 0;
			if (overflow)
				return BigIntObject::add(Value::BigInt(a.iVal), Value::BigInt(b.iVal));
			else
				return Value::Int(res);
		} else if (a.type == ValueType::STRING || b.type == ValueType::STRING) {
			return Value::String(valueToString(a) + valueToString(b));
		} else if (a.isNumber() && b.isNumber() && (a.type == ValueType::FLOAT || b.type == ValueType::FLOAT)) {
			return Value::Float(a.asFloat() + b.asFloat());
		} else if (a.isNumber() && b.isNumber() && (a.type == ValueType::BIGINT || b.type == ValueType::BIGINT)) {
			return BigIntObject::add(a, b);
		} else if (a.type == ValueType::VECTOR && b.type == ValueType::VECTOR) {
			auto *v1 = static_cast<VectorObject *>(a.ref.get());
			auto *v2 = static_cast<VectorObject *>(b.ref.get());
			if (v1->elements.size() != v2->elements.size())
				throw std::runtime_error("Vector dimension mismatch");
			std::vector<Value> res;
			res.reserve(v1->elements.size());
			for (size_t i = 0; i < v1->elements.size(); i++) {
				Value x = v1->elements[i];
				Value y = v2->elements[i];
				if (x.type == ValueType::INT && y.type == ValueType::INT) {
					long long r = wrapAdd(x.iVal, y.iVal);
					bool ovf = ((x.iVal ^ r) & (y.iVal ^ r)) < 0;
					if (ovf)
						res.push_back(BigIntObject::add(Value::BigInt(x.iVal), Value::BigInt(y.iVal)));
					else
						res.push_back(Value::Int(r));
				} else if (x.type == ValueType::BIGINT || y.type == ValueType::BIGINT) {
					res.push_back(BigIntObject::add(x, y));
				} else {
					res.push_back(Value::Float(x.asFloat() + y.asFloat()));
				}
			}
			return Value::Vector(res);
		} else if (a.isNumber() && b.isNumber()) {
			return Value::Float(a.asFloat() + b.asFloat());
		}
		throwOperandError("+", a, b);
	} else if (op == TokenType::MINUS) {
		if (a.type == ValueType::INT && a.iVal == 0 && b.type == ValueType::VECTOR) {
			// the parser turns unary `-v` into `0 - v`: negate every component
			std::vector<Value> res;
			for (const auto &el : static_cast<VectorObject *>(b.ref.get())->elements)
				res.push_back(EvaluateConstBinary(TokenType::MINUS, a, el));
			return Value::Vector(res);
		}
		if (a.type == ValueType::INT && b.type == ValueType::INT) {
			long long res = wrapSub(a.iVal, b.iVal);
			bool overflow = ((a.iVal ^ b.iVal) & (a.iVal ^ res)) < 0;
			if (overflow)
				return BigIntObject::sub(Value::BigInt(a.iVal), Value::BigInt(b.iVal));
			else
				return Value::Int(res);
		} else if (a.isNumber() && b.isNumber() && (a.type == ValueType::FLOAT || b.type == ValueType::FLOAT)) {
			return Value::Float(a.asFloat() - b.asFloat());
		} else if (a.isNumber() && b.isNumber() && (a.type == ValueType::BIGINT || b.type == ValueType::BIGINT)) {
			return BigIntObject::sub(a, b);
		} else if (a.type == ValueType::VECTOR && b.type == ValueType::VECTOR) {
			auto *v1 = static_cast<VectorObject *>(a.ref.get());
			auto *v2 = static_cast<VectorObject *>(b.ref.get());
			if (v1->elements.size() != v2->elements.size())
				throw std::runtime_error("Vector dimension mismatch");
			std::vector<Value> res;
			res.reserve(v1->elements.size());
			for (size_t i = 0; i < v1->elements.size(); i++) {
				Value x = v1->elements[i];
				Value y = v2->elements[i];
				if (x.type == ValueType::INT && y.type == ValueType::INT) {
					long long r = wrapSub(x.iVal, y.iVal);
					bool ovf = ((x.iVal ^ y.iVal) & (x.iVal ^ r)) < 0;
					if (ovf)
						res.push_back(BigIntObject::sub(Value::BigInt(x.iVal), Value::BigInt(y.iVal)));
					else
						res.push_back(Value::Int(r));
				} else if (x.type == ValueType::BIGINT || y.type == ValueType::BIGINT) {
					res.push_back(BigIntObject::sub(x, y));
				} else {
					res.push_back(Value::Float(x.asFloat() - y.asFloat()));
				}
			}
			return Value::Vector(res);
		} else if (a.isNumber() && b.isNumber()) {
			return Value::Float(a.asFloat() - b.asFloat());
		}
		throwOperandError("-", a, b);
	} else if (op == TokenType::SLASH) {
		if (a.type == ValueType::VECTOR) {
			if (!b.isNumber())
				throw OperandTypeError("Vector can only be divided by a number");
			double s = b.asFloat();
			if (s == 0.0)
				throw std::runtime_error("Vector division by zero");
			auto *v = static_cast<VectorObject *>(a.ref.get());
			std::vector<Value> res;
			res.reserve(v->elements.size());
			for (const auto &elem : v->elements) {
				res.push_back(Value::Float(elem.asFloat() / s));
			}
			return Value::Vector(res);
		} else if (b.type == ValueType::VECTOR) {
			throw OperandTypeError("Cannot divide by a vector");
		} else if (a.isNumber() && b.isNumber()) {
			double da = a.asFloat(), db = b.asFloat();
			if (db == 0.0)
				throw std::runtime_error("Division by zero");
			if (isIntLike(a) && isIntLike(b) && (a.type == ValueType::BIGINT || b.type == ValueType::BIGINT)) {
				// exact quotient scaled to >= 64 bits plus a sticky bit, so the double is correctly rounded
				BigIntObject tx(0), ty(0);
				const BigIntObject &bx = a.type == ValueType::BIGINT ? *static_cast<BigIntObject *>(a.ref.get()) : (tx = BigIntObject(a.asInt()));
				const BigIntObject &by = b.type == ValueType::BIGINT ? *static_cast<BigIntObject *>(b.ref.get()) : (ty = BigIntObject(b.asInt()));
				auto bitLen = [](const BigIntObject &v) { return (long long)(v.chunks.size() - 1) * 32 + (32 - __builtin_clz(v.chunks.back() ? v.chunks.back() : 1)); };
				long long shift = std::max(0LL, 66 - (bitLen(bx) - bitLen(by)));
				BigIntObject num = bx;
				num.isNegative = false;
				BigIntObject den = by;
				den.isNegative = false;
				auto qr = (num << shift).divMod(den);
				BigIntObject q = (qr.first << 1);
				if (!(qr.second.chunks.size() == 1 && qr.second.chunks[0] == 0))
					q.chunks[0] |= 1;
				double d = std::ldexp(q.toDouble(), -(int)(shift + 1));
				return Value::Float(bx.isNegative != by.isNegative ? -d : d);
			}
			return Value::Float(da / db);
		}
		throwOperandError("/", a, b);
	} else if (op == TokenType::STAR) {
		if ((a.type == ValueType::BYTES && b.type == ValueType::INT) || (a.type == ValueType::INT && b.type == ValueType::BYTES)) {
			const auto &src = bytesOf(a.type == ValueType::BYTES ? a : b);
			long long count = a.type == ValueType::BYTES ? b.iVal : a.iVal;
			std::vector<uint8_t> res;
			if (count > 0 && !src.empty()) {
				if ((unsigned long long)count > 500000000ULL / src.size()) // not size * count: that wraps for a huge count
					throw MemoryError("bytes repetition too large", 0, 0);
				res.reserve(src.size() * count);
				for (long long i = 0; i < count; i++)
					res.insert(res.end(), src.begin(), src.end());
			}
			return Value::Bytes(std::move(res));
		}
		if (a.type == ValueType::STRING && b.type == ValueType::INT) {
			std::string res;
			std::string base = a.asString();
			long long count = b.asInt();
			if (count < 0)
				count = 0;
			if (count > 1000000)
				throw std::runtime_error("String repetition too large");
			for (long long i = 0; i < count; i++)
				res += base;
			return Value::String(res);
		} else if (a.type == ValueType::VECTOR && b.type == ValueType::VECTOR) {
			auto *v1 = static_cast<VectorObject *>(a.ref.get());
			auto *v2 = static_cast<VectorObject *>(b.ref.get());
			if (v1->elements.size() != v2->elements.size())
				throw std::runtime_error("Vector dimension mismatch");
			Value dot = Value::Int(0);
			for (size_t i = 0; i < v1->elements.size(); i++) {
				Value x = v1->elements[i];
				Value y = v2->elements[i];
				Value prod;
				if (x.type == ValueType::INT && y.type == ValueType::INT) {
					long long r;
					bool ovf = __builtin_mul_overflow(x.iVal, y.iVal, &r);
					if (ovf)
						prod = BigIntObject::mul(Value::BigInt(x.iVal), Value::BigInt(y.iVal));
					else
						prod = Value::Int(r);
				} else if (x.type == ValueType::BIGINT || y.type == ValueType::BIGINT) {
					prod = BigIntObject::mul(x, y);
				} else {
					prod = Value::Float(x.asFloat() * y.asFloat());
				}
				if (dot.type == ValueType::INT && prod.type == ValueType::INT) {
					long long r = wrapAdd(dot.iVal, prod.iVal);
					bool ovf = ((dot.iVal ^ r) & (prod.iVal ^ r)) < 0;
					if (ovf)
						dot = BigIntObject::add(Value::BigInt(dot.iVal), Value::BigInt(prod.iVal));
					else
						dot = Value::Int(r);
				} else if (dot.type == ValueType::BIGINT || prod.type == ValueType::BIGINT) {
					dot = BigIntObject::add(dot, prod);
				} else {
					dot = Value::Float(dot.asFloat() + prod.asFloat());
				}
			}
			return dot;
		} else if ((a.type == ValueType::VECTOR && b.isNumber()) || (a.isNumber() && b.type == ValueType::VECTOR)) {
			VectorObject *vec = (a.type == ValueType::VECTOR) ? static_cast<VectorObject *>(a.ref.get()) : static_cast<VectorObject *>(b.ref.get());
			Value scalar = (a.type == ValueType::VECTOR) ? b : a;
			std::vector<Value> res;
			res.reserve(vec->elements.size());
			for (const auto &elem : vec->elements) {
				if (elem.type == ValueType::INT && scalar.type == ValueType::INT) {
					long long r;
					bool ovf = __builtin_mul_overflow(elem.iVal, scalar.iVal, &r);
					if (ovf)
						res.push_back(BigIntObject::mul(Value::BigInt(elem.iVal), Value::BigInt(scalar.iVal)));
					else
						res.push_back(Value::Int(r));
				} else if (elem.type == ValueType::BIGINT || scalar.type == ValueType::BIGINT) {
					res.push_back(BigIntObject::mul(elem, scalar));
				} else {
					res.push_back(Value::Float(elem.asFloat() * scalar.asFloat()));
				}
			}
			return Value::Vector(res);
		} else if (a.type == ValueType::INT && b.type == ValueType::INT) {
			long long res;
			bool overflow = __builtin_mul_overflow(a.iVal, b.iVal, &res);
			if (overflow)
				return BigIntObject::mul(Value::BigInt(a.iVal), Value::BigInt(b.iVal));
			else
				return Value::Int(res);
		} else if (a.isNumber() && b.isNumber() && (a.type == ValueType::FLOAT || b.type == ValueType::FLOAT)) {
			return Value::Float(a.asFloat() * b.asFloat());
		} else if (a.isNumber() && b.isNumber() && (a.type == ValueType::BIGINT || b.type == ValueType::BIGINT)) {
			return BigIntObject::mul(a, b);
		} else if (a.isNumber() && b.isNumber()) {
			return Value::Float(a.asFloat() * b.asFloat());
		}
		throwOperandError("*", a, b);
	} else if (op == TokenType::FLOOR_DIV) {
		if (a.type == ValueType::VECTOR) {
			if (!b.isNumber())
				throw OperandTypeError("Vector can only be floor-divided by a number");
			if (b.asFloat() == 0.0)
				throw std::runtime_error("Vector floor division by zero");
			auto *v = static_cast<VectorObject *>(a.ref.get());
			std::vector<Value> res;
			res.reserve(v->elements.size());
			for (const auto &elem : v->elements)
				res.push_back(EvaluateConstBinary(op, elem, b)); // each component as `//` on two numbers: exact, floors
			return Value::Vector(res);
		} else if (b.type == ValueType::VECTOR) {
			throw OperandTypeError("Cannot floor-divide by a vector");
		} else if (a.type == ValueType::INT && b.type == ValueType::INT) {
			if (b.iVal == 0)
				throw std::runtime_error("Division by zero");
			if (a.iVal == LLONG_MIN && b.iVal == -1)
				return Value::BigInt(std::string("9223372036854775808")); // the one int quotient that does not fit: 2^63
			// floors like the float path (-7 // 2 == -4)
			long long q = a.iVal / b.iVal, r = wrapSub(a.iVal, wrapMul(q, b.iVal));
			return Value::Int((r != 0 && ((r ^ b.iVal) < 0)) ? q - 1 : q);
		} else if (a.isNumber() && b.isNumber() && (a.type == ValueType::FLOAT || b.type == ValueType::FLOAT)) {
			double db = b.asFloat();
			if (db == 0.0)
				throw std::runtime_error("Division by zero");
			return floorToInt(a.asFloat() / db);
		} else if (isIntLike(a) && isIntLike(b)) {
			if (b.type == ValueType::INT && b.iVal == 0)
				throw std::runtime_error("Division by zero");
			BigIntObject tx(0), ty(0);
			const BigIntObject &bx = a.type == ValueType::BIGINT ? *static_cast<BigIntObject *>(a.ref.get()) : (tx = BigIntObject(a.asInt()));
			const BigIntObject &by = b.type == ValueType::BIGINT ? *static_cast<BigIntObject *>(b.ref.get()) : (ty = BigIntObject(b.asInt()));
			if (by.chunks.size() == 1 && by.chunks[0] == 0) // a zero held as a bigint
				throw std::runtime_error("Division by zero");
			auto qr = bx.divMod(by);
			if (!(qr.second.chunks.size() == 1 && qr.second.chunks[0] == 0) && qr.second.isNegative != by.isNegative)
				qr.first = qr.first - BigIntObject(1);
			return Value::BigInt(std::make_shared<BigIntObject>(qr.first));
		} else if (a.isNumber() && b.isNumber()) {
			double db = b.asFloat();
			if (db == 0.0)
				throw std::runtime_error("Division by zero");
			return floorToInt(a.asFloat() / db);
		}
		throwOperandError("//", a, b);
	} else if (op == TokenType::MOD) {
		// the result takes the sign of the divisor, matching floor division
		auto floorMod = [](double x, double y) {
			double r = std::fmod(x, y);
			return (r != 0 && ((r < 0) != (y < 0))) ? r + y : r;
		};
		if (a.type == ValueType::INT && b.type == ValueType::INT) {
			if (b.iVal == 0)
				throw std::runtime_error("Modulo by zero");
			if (b.iVal == -1)
				return Value::Int(0);
			long long r = a.iVal % b.iVal;
			return Value::Int((r != 0 && ((r ^ b.iVal) < 0)) ? r + b.iVal : r);
		} else if (a.isNumber() && b.isNumber() && (a.type == ValueType::FLOAT || b.type == ValueType::FLOAT)) {
			double db = b.asFloat();
			if (db == 0.0)
				throw std::runtime_error("Modulo by zero");
			return Value::Float(floorMod(a.asFloat(), db));
		} else if (isIntLike(a) && isIntLike(b)) {
			if (b.type == ValueType::INT && b.iVal == 0)
				throw std::runtime_error("Modulo by zero");
			BigIntObject tx(0), ty(0);
			const BigIntObject &bx = a.type == ValueType::BIGINT ? *static_cast<BigIntObject *>(a.ref.get()) : (tx = BigIntObject(a.asInt()));
			const BigIntObject &by = b.type == ValueType::BIGINT ? *static_cast<BigIntObject *>(b.ref.get()) : (ty = BigIntObject(b.asInt()));
			if (by.chunks.size() == 1 && by.chunks[0] == 0)
				throw std::runtime_error("Modulo by zero");
			auto qr = bx.divMod(by);
			BigIntObject r = qr.second;
			if (!(r.chunks.size() == 1 && r.chunks[0] == 0) && r.isNegative != by.isNegative)
				r = r + by;
			return Value::BigInt(std::make_shared<BigIntObject>(r));
		} else if (a.isNumber() && b.isNumber()) {
			if (b.asFloat() == 0)
				throw std::runtime_error("Modulo by zero");
			return Value::Float(floorMod(a.asFloat(), b.asFloat()));
		}
		throwOperandError("%", a, b);
	} else if (op == TokenType::BITWISE_AND) {
		if (a.type == ValueType::INT && b.type == ValueType::INT)
			return Value::Int(a.iVal & b.iVal);
		else if (a.type == ValueType::BIGINT || b.type == ValueType::BIGINT)
			return BigIntObject::bit_and(a, b);
	} else if (op == TokenType::BITWISE_OR) {
		if (a.type == ValueType::INT && b.type == ValueType::INT)
			return Value::Int(a.iVal | b.iVal);
		else if (a.type == ValueType::BIGINT || b.type == ValueType::BIGINT)
			return BigIntObject::bit_or(a, b);
	} else if (op == TokenType::BITWISE_XOR) {
		if (a.type == ValueType::INT && b.type == ValueType::INT)
			return Value::Int(a.iVal ^ b.iVal);
		else if (a.type == ValueType::BIGINT || b.type == ValueType::BIGINT)
			return BigIntObject::bit_xor(a, b);
	} else if (op == TokenType::BITWISE_SHL) {
		if (a.type == ValueType::INT && b.type == ValueType::INT) {
			if (b.iVal < 0)
				throw std::runtime_error("Negative shift count");
			long long r;
			if (a.iVal == 0)
				return Value::Int(0);
			if (b.iVal >= 63 || __builtin_mul_overflow(a.iVal, 1LL << b.iVal, &r))
				return BigIntObject::bit_shl(Value::BigInt(a.iVal), b);
			return Value::Int(r);
		}
		else if ((a.type == ValueType::BIGINT || b.type == ValueType::BIGINT) && isIntLike(a) && isIntLike(b)) {
			if (b.type == ValueType::BIGINT || b.iVal < 0)
				throw std::runtime_error(b.type == ValueType::BIGINT && !static_cast<BigIntObject *>(b.ref.get())->isNegative ? "Shift count too large" : "Negative shift count");
			return BigIntObject::bit_shl(a, b);
		}
	} else if (op == TokenType::BITWISE_SHR) {
		if (a.type == ValueType::INT && b.type == ValueType::INT) {
			if (b.iVal < 0)
				throw std::runtime_error("Negative shift count");
			return Value::Int(b.iVal >= 63 ? (a.iVal < 0 ? -1 : 0) : a.iVal >> b.iVal);
		}
		else if ((a.type == ValueType::BIGINT || b.type == ValueType::BIGINT) && isIntLike(a) && isIntLike(b)) {
			if (b.type == ValueType::BIGINT || b.iVal < 0)
				throw std::runtime_error(b.type == ValueType::BIGINT && !static_cast<BigIntObject *>(b.ref.get())->isNegative ? "Shift count too large" : "Negative shift count");
			return BigIntObject::bit_shr(a, b);
		}
	} else if (op == TokenType::POW) {
		if (isIntLike(a) && b.type == ValueType::INT && b.iVal < 0) {
			// a negative exponent has no integer result: 2 ** -1 == 0.5
			if (a.type == ValueType::INT && a.iVal == 0)
				throw std::runtime_error("Division by zero: 0 cannot be raised to a negative power");
			return Value::Float(std::pow(a.asFloat(), b.asFloat()));
		}
		if (a.isNumber() && b.isNumber() && (a.type == ValueType::FLOAT || b.type == ValueType::FLOAT)) {
			if (a.asFloat() == 0.0 && b.asFloat() < 0)
				throw std::runtime_error("Division by zero: 0 cannot be raised to a negative power");
			return Value::Float(std::pow(a.asFloat(), b.asFloat()));
		} else if (isIntLike(a) && isIntLike(b)) {
			if (a.type == ValueType::INT && b.type == ValueType::INT) {
				// fall through to the exact int loop below
			} else
				return BigIntObject::pow(a, b);
		}
		if (a.type == ValueType::INT && b.type == ValueType::INT) {
			// exact exponentiation by squaring; std::pow is a double and is wrong above 2^53
			long long r = 1, base = a.iVal, e = b.iVal;
			while (e) {
				if ((e & 1) && __builtin_mul_overflow(r, base, &r))
					return BigIntObject::pow(a, b);
				e >>= 1;
				if (e && __builtin_mul_overflow(base, base, &base))
					return BigIntObject::pow(a, b);
			}
			return Value::Int(r);
		} else if (a.isNumber() && b.isNumber()) {
			return Value::Float(std::pow(a.asFloat(), b.asFloat()));
		}
		throwOperandError("**", a, b);
	} else if (op == TokenType::LT) {
		if (a.isNumber() && b.isNumber()) {
			int c = numCompare(a, b);
			return Value::Bool(c == -1);
		}
		if (a.type == ValueType::STRING && b.type == ValueType::STRING)
			return Value::Bool(valueToString(a) < valueToString(b));
		throwOperandError("<", a, b);
	} else if (op == TokenType::LTE) {
		if (a.isNumber() && b.isNumber()) {
			int c = numCompare(a, b);
			return Value::Bool(c == -1 || c == 0);
		}
		if (a.type == ValueType::STRING && b.type == ValueType::STRING)
			return Value::Bool(valueToString(a) <= valueToString(b));
		throwOperandError("<=", a, b);
	} else if (op == TokenType::GT) {
		if (a.isNumber() && b.isNumber()) {
			int c = numCompare(a, b);
			return Value::Bool(c == 1);
		}
		if (a.type == ValueType::STRING && b.type == ValueType::STRING)
			return Value::Bool(valueToString(a) > valueToString(b));
		throwOperandError(">", a, b);
	} else if (op == TokenType::GTE) {
		if (a.isNumber() && b.isNumber()) {
			int c = numCompare(a, b);
			return Value::Bool(c == 1 || c == 0);
		}
		if (a.type == ValueType::STRING && b.type == ValueType::STRING)
			return Value::Bool(valueToString(a) >= valueToString(b));
		throwOperandError(">=", a, b);
	} else if (op == TokenType::EQ) {
		return Value::Bool(a.looseEquals(b));
	} else if (op == TokenType::NEQ) {
		return Value::Bool(!a.looseEquals(b));
	} else if (op == TokenType::STRICT_EQ) {
		return Value::Bool(a.strictEquals(b));
	} else if (op == TokenType::STRICT_NEQ) {
		return Value::Bool(!a.strictEquals(b));
	} else if (op == TokenType::AND) {
		return Value::Bool(a.isTruthy() && b.isTruthy());
	} else if (op == TokenType::OR) {
		return Value::Bool(a.isTruthy() || b.isTruthy());
	}
	const char *sym = op == TokenType::BITWISE_AND ? "&&" : op == TokenType::BITWISE_OR ? "||" : op == TokenType::BITWISE_XOR ? "^^" : op == TokenType::BITWISE_SHL ? "<<" : op == TokenType::BITWISE_SHR ? ">>" : "this operator";
	throwOperandError(sym, a, b);
}

// `catch X` matches X and every error type below it (also used by transpiled code)

Value buildSlice(Value start, Value end, Value step, int line, int col) {
	for (Value *part : {&start, &end, &step}) {
		if (part->type == ValueType::REFERENCE && part->get_ptr_safe())
			*part = Value(*part->get_ptr_safe());
		if (part->type == ValueType::FIXED && (part->fw & 0x0F) < 9) // `xs[uint8(2):]`: any integer kind, as for an index
			*part = fixedToPlain(*part);
		if (part->type != ValueType::INT && part->type != ValueType::NONE && part->type != ValueType::NOTYPE)
			throw TypeError("Slice bounds and steps must be int, got " + typeSpecName(part->type), line, col);
	}
	return Value::Slice(start, end, step);
}

// base[index] without dunders: the VM's OP_GET_INDEX, also called by transpiled code
Value indexValue(Value base, const Value &index0, int line, int col) {
	const Value index = index0.type == ValueType::FIXED && (index0.fw & 0x0F) < 9 ? fixedToPlain(index0) : index0;
	while (base.type == ValueType::REFERENCE) {
		if (!base.get_ptr_safe())
			throw RuntimeError("Dead-end reference", line, col);
		base = *(base.get_ptr_safe());
	}
	if (index.type == ValueType::RANGE && (base.type == ValueType::LIST || base.type == ValueType::BYTES || base.type == ValueType::TUPLE || base.type == ValueType::VECTOR || base.type == ValueType::STRING)) {
		// a range index slices like a[lo:hi:step]; an inclusive end becomes hi + 1
		auto *r = static_cast<RangeObject *>(index.ref.get());
		if (!r->isFloat && !r->isValid && r->step <= 0) // an empty range selects nothing, like an empty slice
			return indexValue(base, Value::Slice(Value::Int(0), Value::Int(0), Value::Int(1)), line, col);
		if (r->isFloat || r->step <= 0)
			throw IndexError("A range used as an index must be a non-empty integer range with a positive step", line, col);
		// ruling 10 (2026-12-14): the bounds are slice bounds, a negative one counts from the back at either end (`a[0..-1]` is `a[0:-1]`);
		// a range that runs backwards (start past end) selects nothing, as the slice does
		long long lo = (long long)r->start + (r->startInclusive ? 0 : (long long)r->step);
		Value hi = Value::Int((long long)r->end + (r->endInclusive ? 1 : 0));
		if (r->endInclusive && r->end == -1)
			hi = Value::None(); // `a[1...-1]` includes the last element
		return indexValue(base, Value::Slice(Value::Int(lo), hi, Value::Int((long long)r->step)), line, col);
	}
	struct Run { // the selected positions: `count` of them from `at` on
		long long at, step;
		size_t count;
		long long operator[](size_t k) const { return at + (long long)k * step; }
	};
	auto getSliceIndices = [&](size_t rawLen) -> Run {
		auto *s = static_cast<SliceObject *>(index.ref.get());
		long long len = (long long)rawLen;
		long long step = 1;
		if (s->step.type == ValueType::INT)
			step = std::clamp(s->step.asInt(), -len - 1, len + 1); // a longer step selects the same single element, and `i += step` cannot wrap
		if (step == 0)
			throw ValueError("Slice step cannot be zero", line,
				col);
		long long start, end;
		if (step > 0) {
			start = (s->start.type == ValueType::INT)
						  ? s->start.asInt()
						  : 0;
			end = (s->end.type == ValueType::INT) ? s->end.asInt()
															  : len;
		} else {
			start = (s->start.type == ValueType::INT)
						  ? s->start.asInt()
						  : len - 1;
			end = (s->end.type == ValueType::INT) ? s->end.asInt()
															  : -1;
		}
		if (s->start.type == ValueType::INT && start < 0)
			start += len;
		if (s->end.type == ValueType::INT && end < 0)
			end += len;
		if (step > 0) {
			if (start < 0)
				start = 0;
			if (end < 0)
				end = 0;
			if (start > len)
				start = len;
			if (end > len)
				end = len;
		} else {
			if (start > len - 1)
				start = len - 1;
			if (end > len - 1)
				end = len - 1;
			if (start < -1)
				start = -1;
			if (end < -1)
				end = -1;
		}
		// start is inside the sequence whenever anything is selected
		if (step > 0)
			return {start, step, end > start ? (size_t)((end - start - 1) / step + 1) : 0};
		return {start, step, start > end ? (size_t)((unsigned long long)(start - end - 1) / (0 - (unsigned long long)step) + 1) : 0};
	};
		switch (base.type) {
		case ValueType::BYTES: {
			const auto &d = bytesOf(base);
			if (index.type == ValueType::SLICE) {
				const Run r = getSliceIndices(d.size());
				std::vector<uint8_t> out(r.count);
				for (size_t k = 0; k < r.count; k++)
					out[k] = d[r[k]];
				return Value::Bytes(std::move(out));
			}
			if (!index.isNumber() || index.type == ValueType::FLOAT || index.type == ValueType::BOOL)
				throw TypeError("Bytes index must be int or slice", line, col);
			long long idx = index.asInt();
			if (idx < 0)
				idx += d.size();
			if (idx < 0 || idx >= (long long)d.size())
				throw IndexError("Bytes index out of range", line, col);
			return Value::Fixed(FW_U8, d[idx]);
		}
		case ValueType::LIST: {
			auto *list = static_cast<ListObject *>(base.ref.get());
			if (index.type == ValueType::SLICE) {
				const Run r = getSliceIndices(list->elements.size());
				auto newList = std::make_shared<ListObject>();
				newList->elements.reserve(r.count);
				for (size_t k = 0; k < r.count; k++)
					newList->elements.push_back(list->elements[r[k]]);
				return Value::FromExisting(std::move(newList), ValueType::LIST);
			} else {
				if (!index.isNumber() || index.type == ValueType::FLOAT || index.type == ValueType::BOOL)
					throw TypeError("List index must be int or slice",
						line, col);
				long long idx = index.asInt();
				if (idx < 0)
					idx += list->elements.size();
				if (idx < 0 ||
					 idx >= (long long)list->elements.size())
					throw IndexError("List index out of range", line,
						col);
				return (list->elements[idx]);
			}
			break;
		}
		case ValueType::SET: {
			throw TypeError("A set has no positions: it does not support indexing or slicing", line, col);
		}
		case ValueType::VECTOR: {
			auto *vec = static_cast<VectorObject *>(base.ref.get());
			if (index.type == ValueType::SLICE) {
				const Run r = getSliceIndices(vec->elements.size());
				std::vector<Value> newElems;
				newElems.reserve(r.count);
				for (size_t k = 0; k < r.count; k++)
					newElems.push_back(vec->elements[r[k]]);
				return (Value::Vector(newElems));
			} else {
				if (!index.isNumber() || index.type == ValueType::FLOAT || index.type == ValueType::BOOL)
					throw TypeError(
						"Vector index must be int or slice", line,
						col);
				long long idx = index.asInt();
				if (idx < 0)
					idx += vec->elements.size();
				if (idx < 0 ||
					 idx >= (long long)vec->elements.size())
					throw IndexError("Vector index out of range",
						line, col);
				return (vec->elements[idx]);
			}
			break;
		}
		case ValueType::TUPLE: {
			auto *tuple = static_cast<TupleObject *>(base.ref.get());
			if (index.type == ValueType::SLICE) {
				const Run r = getSliceIndices(tuple->elements.size());
				std::vector<Value> newElems;
				newElems.reserve(r.count);
				for (size_t k = 0; k < r.count; k++)
					newElems.push_back(tuple->elements[r[k]]);
				return (Value::Tuple(newElems));
			} else {
				if (!index.isNumber() || index.type == ValueType::FLOAT || index.type == ValueType::BOOL)
					throw TypeError(
						"Tuple index must be int or slice", line,
						col);
				long long idx = index.asInt();
				if (idx < 0)
					idx += tuple->elements.size();
				if (idx < 0 ||
					 idx >= (long long)tuple->elements.size())
					throw IndexError("Tuple index out of range", line,
						col);
				return (tuple->elements[idx]);
			}
			break;
		}
		case ValueType::DICT: {
			auto *dict = static_cast<DictObject *>(base.ref.get());
			if (index.type == ValueType::SLICE)
				throw TypeError("A dictionary has no slices: index it with one key", line, col);
			dict->refreshModule(index);
			if (dict->items.count(index) == 0)
				throw KeyError(
					"Key not found: " + valueToString(index), line,
					col);
			return (dict->items.at(index));
			break;
		}
		case ValueType::STRING: {
			const string &s = base.asString(); // no copy: `s[i]` in a loop must not be quadratic (base is held by the caller for the whole call)
			if (index.type == ValueType::SLICE) {
				const Run r = getSliceIndices(s.length());
				if (r.step == 1)
					return Value::String(r.count ? s.substr((size_t)r.at, r.count) : string());
				string newStr;
				newStr.reserve(r.count);
				for (size_t k = 0; k < r.count; k++)
					newStr += s[r[k]];
				return (Value::String(newStr));
			} else {
				if (!index.isNumber() || index.type == ValueType::FLOAT || index.type == ValueType::BOOL)
					throw TypeError(
						"String index must be int or slice", line,
						col);
				long long idx = index.asInt();
				if (idx < 0)
					idx += s.length();
				if (idx < 0 || idx >= (long long)s.length())
					throw IndexError("String index out of range",
						line, col);
				return (Value::String(string(1, s[idx])));
			}
			break;
		}
		case ValueType::RANGE: {
			auto *rng = static_cast<RangeObject *>(base.ref.get());
			long long len = rangeLength(rng);
			double first = rng->start + (rng->startInclusive ? 0 : rng->step);
			auto elem = [&](long long i) {
				double val = first + (double)i * rng->step;
				return rng->isFloat ? Value::Float(val) : Value::Int((long long)val);
			};
			if (index.type == ValueType::SLICE) {
				// slicing a range gives a list of the selected values
				std::vector<Value> picked;
				const Run r = getSliceIndices(len);
				picked.reserve(r.count);
				for (size_t k = 0; k < r.count; k++)
					picked.push_back(elem(r[k]));
				return Value::List(picked);
			}
			if (!index.isNumber() || index.type == ValueType::FLOAT || index.type == ValueType::BOOL)
				throw TypeError("Range index must be int or slice", line, col);
			long long idx = index.asInt();
			if (idx < 0)
				idx += len;
			if (idx < 0 || idx >= len)
				throw IndexError("Range index out of range", line, col);
			return elem(idx);
		}
		default:
			throw TypeError("Object is not subscriptable", line, col);
			break;
		}
}

// ---------------------------------------------------------------------------
// Declared types (TypeSpec): `list()[int(), string()]`, `int()|@const list()[@string()]`
// ---------------------------------------------------------------------------
// D198: set while a union is searched for a member the value fits without any widening (int to float / bigint): that member wins over a converting one
static thread_local bool g_exactFit = false;
static bool baseFits(ValueType have, ValueType want) {
	if (want == ValueType::NOTYPE || have == want)
		return true;
	if (want == ValueType::BIGINT) // int() is limited to machine integers: only bigint() takes a BigInt
		return have == ValueType::INT && !g_exactFit;
	if (want == ValueType::FLOAT) // an int is accepted where a float is declared, as for params
		return (have == ValueType::INT || have == ValueType::BIGINT) && !g_exactFit;
	if (want == ValueType::FUNCTION)
		return have == ValueType::NATIVE_FUNCTION;
	return false;
}

static const TypeSpec *fitAlt(const Value &v, const TypeSpec &a, bool element);
// a plain int or float takes a fixed-width type when the value fits (`let x: uint8 = 5`); a fixed value must have exactly that kind
static bool fixedAccepts(const Value &x, const TypeSpec &a) {
	if (a.base != ValueType::FIXED)
		return a.base == ValueType::NOTYPE;
	if (x.type == ValueType::FIXED)
		return fwKind(x) == a.fw;
	if (x.type == ValueType::INT) {
		if (!fwIsFloat(a.fw))
			return fwFits(a.fw, x.iVal);
		long long lim = a.fw == FW_F32 ? (1LL << 24) : (1LL << 53);
		return x.iVal >= -lim && x.iVal <= lim;
	}
	if (x.type == ValueType::BIGINT) { // a literal past int64 (`let big: uint64 = 18446744073709551615`)
		y_i128 w;
		return !fwIsFloat(a.fw) && bigToI128(x, w) && fwFits(a.fw, w);
	}
	if (x.type == ValueType::FLOAT)
		return fwIsFloat(a.fw) && (a.fw == FW_F64 || !std::isfinite(x.fVal) || std::fabs(x.fVal) <= 3.4028234663852886e38);
	return false;
}
// the value converted to the fixed type of alt (only after fixedAccepts)
static Value toFixedKind(const Value &x, uint8_t k) {
	if (x.type == ValueType::FIXED)
		return x;
	if (x.type == ValueType::BIGINT) {
		y_i128 w = 0;
		bigToI128(x, w);
		return Value::Fixed(k, (long long)(unsigned long long)w);
	}
	if (fwIsFloat(k))
		return Value::FixedFloat(k, x.asFloat());
	return Value::Fixed(k, x.iVal);
}
static bool hasBigintAlt(const TypeSpec &s) {
	for (const auto &a : s.alts)
		if (a->base == ValueType::BIGINT)
			return true;
	return false;
}
// `uint8 | bigint`: a value that widened past uint8 (uint16, uint32, ...) still fits the union
static const TypeSpec *fitWidened(const Value &v, const TypeSpec &s) {
	const Value &x = v.type == ValueType::REFERENCE && v.get_ptr_safe() ? *v.get_ptr_safe() : v;
	if (x.type != ValueType::FIXED || !(x.fw & FW_PROMOTE) || fwIsFloat(fwKind(x)))
		return nullptr;
	const TypeSpec *big = nullptr;
	bool kind = false;
	for (const auto &a : s.alts) {
		if (a->base == ValueType::BIGINT)
			big = a.get();
		else if (a->base == ValueType::FIXED && !fwIsFloat(a->fw) && fwIsSigned(a->fw) == fwIsSigned(fwKind(x)) && fwBits(a->fw) <= fwBits(fwKind(x)))
			kind = true;
	}
	return big && kind ? big : nullptr;
}
static ClassObject *classNamed(const string &name);
__attribute__((noinline)) static const TypeSpec *fitEnumValue(const Value &x, const TypeSpec &a); // out of line: fitAlt stays small
__attribute__((noinline)) static const TypeSpec *fitEnumValue(const Value &x, const TypeSpec &a) {
	return enumFitsValue(classNamed(a.className), x) ? &a : nullptr;
}
bool isEnumTypeName(const string &name) { return classIsA(classNamed(name), "Enum"); }

// the class a type name stands for (looked up in the running program's globals), or nullptr
__attribute__((noinline)) static ClassObject *classNamed(const string &name) {
	if (taskCtx().activeVMs.empty())
		return nullptr;
	VM &vm = *taskCtx().activeVMs.back();
	if (size_t dot = name.find('.'); dot != string::npos) { // `Module.Name`: a class inside a library's namespace
		Var &mv = vm.globals->lookup(name.substr(0, dot));
		const Value &m = mv.alias ? *mv.alias : mv.value;
		if (m.type != ValueType::CLASS)
			return nullptr;
		auto &sf = static_cast<ClassObject *>(m.ref.get())->staticFields;
		auto it = sf.find(name.substr(dot + 1));
		return it != sf.end() && it->second.type == ValueType::CLASS ? static_cast<ClassObject *>(it->second.ref.get()) : nullptr;
	}
	Var &var = vm.globals->lookup(name);
	const Value &c = var.alias ? *var.alias : var.value;
	if (c.type == ValueType::CLASS)
		return static_cast<ClassObject *>(c.ref.get());
	// a class defined inside a function is a local on the stack
	for (size_t i = vm.stack.size(), seen = 0; i-- > 0 && seen < 256; seen++) {
		const Value &v = vm.stack[i];
		if (v.type == ValueType::CLASS && static_cast<ClassObject *>(v.ref.get())->name == name)
			return static_cast<ClassObject *>(v.ref.get());
	}
	return nullptr;
}

// the alternative of s that v fits, or nullptr
static const TypeSpec *fitSpec(const Value &v, const TypeSpec &s, bool element) {
	if (s.alts.empty())
		return fitAlt(v, s, element);
	// two passes: a member the value fits exactly wins, whatever the declared order; then the first member it fits by widening (an inner union inside an exact pass stays exact)
	const bool outerExact = g_exactFit;
	for (int pass = outerExact ? 1 : 0; pass < 2; pass++) {
		g_exactFit = pass == 0 || outerExact;
		for (const auto &a : s.alts)
			if (fitAlt(v, *a, element)) {
				g_exactFit = outerExact;
				if (a->base != ValueType::FIXED)
					return a.get();
				for (const auto &b : s.alts) // `uint8 | Level`: a member of the enum stays the int it is, whatever the written order
					if (b->base == ValueType::INSTANCE && v.type == ValueType::INT && fitAlt(v, *b, element)) {
						g_exactFit = outerExact;
						return b.get();
					}
				// one fixed order for the fixed-width members, whatever the written order: integers by kind (narrow to wide), then floats (owner, 2026-12-17; the native backend's order)
				const TypeSpec *best = a.get();
				for (const auto &b : s.alts)
					if (b->base == ValueType::FIXED && (fwIsFloat(b->fw) != fwIsFloat(best->fw) ? !fwIsFloat(b->fw) : b->fw < best->fw) && fitAlt(v, *b, element))
						best = b.get();
				return best;
			}
	}
	g_exactFit = outerExact;
	return outerExact ? nullptr : fitWidened(v, s);
}

// an element spec that is one plain scalar type (`int`, `string`, ...): no widening, nothing to attach, so a typed collection of it is validated in one tight pass
static bool plainScalarSpec(const TypeSpec &a) {
	return a.alts.empty() && a.args.empty() && !a.isRef && a.className.empty() && a.base != ValueType::FLOAT && a.base != ValueType::FIXED && a.base != ValueType::INSTANCE;
}
static inline bool fitsPlain(const Value &e, const TypeSpec &a) {
	return e.type != ValueType::REFERENCE && e.type != ValueType::FIXED && baseFits(e.type, a.base);
}
static bool fitsAny(const Value &v, const vector<std::shared_ptr<TypeSpec>> &specs) {
	for (const auto &s : specs)
		if (fitSpec(v, *s, true))
			return true;
	return false;
}
static bool allFit(const vector<Value> &elems, const vector<std::shared_ptr<TypeSpec>> &specs) {
	if (specs.size() == 1 && plainScalarSpec(*specs[0])) {
		const TypeSpec &a = *specs[0];
		for (const auto &e : elems)
			if (!fitsPlain(e, a) && !fitSpec(e, a, true))
				return false;
		return true;
	}
	for (const auto &e : elems)
		if (!fitsAny(e, specs))
			return false;
	return true;
}

static const TypeSpec *fitAlt(const Value &v, const TypeSpec &a, bool element) {
	// plain value against a plain spec (int, float, string, ...): no copy of v, same answer as the general path below
	if (v.type != ValueType::REFERENCE && v.type != ValueType::FIXED && a.base != ValueType::FIXED && a.className.empty() && a.args.empty() && !(element && a.isRef))
		return baseFits(v.type, a.base) ? &a : nullptr;
	Value x = v;
	if (element && a.isRef) { // `[@string()]`: the element itself must be a reference
		if (v.type != ValueType::REFERENCE || !v.get_ptr_safe())
			return nullptr;
		x = *v.get_ptr_safe();
	} else {
		while (x.type == ValueType::REFERENCE && x.get_ptr_safe())
			x = *x.get_ptr_safe();
		if (element && v.type == ValueType::REFERENCE && !a.isRef)
			return nullptr; // a reference where a plain value is declared
	}
	if (a.base == ValueType::INSTANCE && !a.className.empty() && x.type != ValueType::INSTANCE) // `Color`: a member's (untagged) value
		return fitEnumValue(x, a);
	if (a.base == ValueType::FIXED || x.type == ValueType::FIXED) {
		if (!fixedAccepts(x, a))
			return nullptr;
		return &a;
	}
	if (!baseFits(x.type, a.base))
		return nullptr;
	if (!a.className.empty()) { // a class name: the instance's class or one of its ancestors; for `class[Name]` the class itself or one of its ancestors
		auto *k = x.type == ValueType::INSTANCE ? static_cast<InstanceObject *>(x.ref.get())->klass : x.type == ValueType::CLASS ? static_cast<ClassObject *>(x.ref.get()) : nullptr;
		bool ok = false;
		const size_t cdot = a.className.rfind('.'); // `Module.Class`: a class knows only its own name
		const string cname = cdot == string::npos ? a.className : a.className.substr(cdot + 1);
		if (k)
			for (auto *m : k->mro)
				ok = ok || m->name == cname;
		if (k && k->name == cname)
			ok = true;
		if (!ok)
			return nullptr;
	}
	if (a.args.empty())
		return &a;
	switch (x.type) {
	case ValueType::LIST:
		return allFit(static_cast<ListObject *>(x.ref.get())->elements, a.args) ? &a : nullptr;
	case ValueType::VECTOR:
		for (const auto &e : static_cast<VectorObject *>(x.ref.get())->elements)
			if (!fitsAny(e, a.args))
				return nullptr;
		return &a;
	case ValueType::SET:
		for (const auto &e : static_cast<SetObject *>(x.ref.get())->elements)
			if (!fitsAny(e, a.args))
				return nullptr;
		return &a;
	case ValueType::TUPLE: { // positional
		const auto &el = static_cast<TupleObject *>(x.ref.get())->elements;
		if (a.variadic) { // tuple[int, ...]: any length
			for (const auto &e : el)
				if (!fitSpec(e, *a.args[0], true))
					return nullptr;
			return &a;
		}
		if (el.size() != a.args.size())
			return nullptr;
		for (size_t i = 0; i < el.size(); i++)
			if (!fitSpec(el[i], *a.args[i], true))
				return nullptr;
		return &a;
	}
	case ValueType::DICT:
		for (const auto &kv : static_cast<DictObject *>(x.ref.get())->items)
			if (!fitSpec(kv.first, *a.args[0], true) || !fitSpec(kv.second, *a.args[1], true))
				return nullptr;
		return &a;
	case ValueType::PAIRED: // `pair[K, V]`: every key fits K and every value fits V
		for (const auto &kv : static_cast<PairedObject *>(x.ref.get())->pairs)
			if (a.args.size() != 2 || !fitSpec(kv.first, *a.args[0], true) || !fitSpec(kv.second, *a.args[1], true))
				return nullptr;
		return &a;
	default:
		return nullptr;
	}
}

// "list()[int(), string()]" for the values actually inside (one level of detail per container)
static string describeValue(const Value &v, int depth = 0) {
	Value x = v;
	string prefix;
	if (x.type == ValueType::REFERENCE && x.get_ptr_safe()) {
		prefix = "@";
		x = *x.get_ptr_safe();
	}
	if (x.type == ValueType::INSTANCE && static_cast<InstanceObject *>(x.ref.get())->klass)
		return prefix + static_cast<InstanceObject *>(x.ref.get())->klass->name; // the class, as the annotation spells it
	string out = prefix + (x.type == ValueType::BIGINT ? "bigint" : x.type == ValueType::FIXED ? fwName(fwKind(x)) : typeName(x.type)) + "()";
	const vector<Value> *seq = nullptr;
	vector<Value> tmp;
	if (x.type == ValueType::LIST)
		seq = &static_cast<ListObject *>(x.ref.get())->elements;
	else if (x.type == ValueType::VECTOR)
		seq = &static_cast<VectorObject *>(x.ref.get())->elements;
	else if (x.type == ValueType::TUPLE)
		seq = &static_cast<TupleObject *>(x.ref.get())->elements;
	else if (x.type == ValueType::SET) {
		for (const auto &e : static_cast<SetObject *>(x.ref.get())->elements)
			tmp.push_back(e);
		seq = &tmp;
	}
	if (x.type == ValueType::DICT && depth <= 2) { // dict()[K, V]: the distinct key kinds, then the value kinds, joined with |
		auto &items = static_cast<DictObject *>(x.ref.get())->items;
		if (items.empty())
			return out;
		vector<string> ks, vs;
		for (const auto &kv : items) {
			string k = describeValue(kv.first, depth + 1), val = describeValue(kv.second, depth + 1);
			if (std::find(ks.begin(), ks.end(), k) == ks.end())
				ks.push_back(k);
			if (std::find(vs.begin(), vs.end(), val) == vs.end())
				vs.push_back(val);
		}
		auto joined = [](const vector<string> &names) { string s; for (size_t i = 0; i < names.size(); i++) s += (i ? "|" : "") + names[i]; return s; };
		return out + "[" + joined(ks) + ", " + joined(vs) + "]";
	}
	if (!seq || seq->empty() || depth > 2)
		return out;
	vector<string> kinds;
	for (const auto &e : *seq) {
		string d = describeValue(e, depth + 1);
		if (x.type == ValueType::TUPLE || std::find(kinds.begin(), kinds.end(), d) == kinds.end())
			kinds.push_back(d);
	}
	out += '[';
	for (size_t i = 0; i < kinds.size(); i++)
		out += (i ? ", " : "") + kinds[i];
	return out + "]";
}

// remember the declared element types on the container (and nested ones) so later writes are checked
static void attachSpec(const Value &v, const TypeSpec *alt, const std::shared_ptr<TypeSpec> &owner);

static std::shared_ptr<TypeSpec> shareAlt(const TypeSpec *alt, const std::shared_ptr<TypeSpec> &owner) {
	// alt lives inside owner: alias its lifetime to owner's
	return std::shared_ptr<TypeSpec>(owner, const_cast<TypeSpec *>(alt));
}

// `list[float]` holds floats, like a `float` variable: an int that fits only by widening is widened in place
static void widenForSpec(const Value &e, const TypeSpec *alt, bool promote = false) {
	if (alt->base == ValueType::FLOAT && (e.type == ValueType::INT || e.type == ValueType::BIGINT))
		const_cast<Value &>(e) = Value::Float(e.asFloat());
	else if (alt->base == ValueType::FIXED && e.type != ValueType::FIXED && e.type != ValueType::REFERENCE)
		const_cast<Value &>(e) = toFixedKind(e, alt->fw);
	if (alt->base == ValueType::FIXED && e.type == ValueType::FIXED && !fwIsFloat(fwKind(e))) { // `list[uint8 | bigint]`: the element widens; `list[uint8]`: it raises
		Value &m = const_cast<Value &>(e);
		m.fw = (m.fw & ~FW_PROMOTE) | (promote ? FW_PROMOTE : 0);
	}
}

static void attachElements(const Value &e, const vector<std::shared_ptr<TypeSpec>> &specs, const std::shared_ptr<TypeSpec> &owner, bool widen = true) {
	for (const auto &s : specs)
		if (const TypeSpec *alt = fitSpec(e, *s, true)) {
			if (widen) {
				bool big = false;
				for (const auto &sp : specs)
					big = big || sp->base == ValueType::BIGINT || hasBigintAlt(*sp);
				widenForSpec(e, alt, big);
			}
			attachSpec(e, alt, owner);
			return;
		}
}

static void attachSpec(const Value &v, const TypeSpec *alt, const std::shared_ptr<TypeSpec> &owner) {
	if (!alt || alt->args.empty())
		return;
	Value x = v;
	while (x.type == ValueType::REFERENCE && x.get_ptr_safe())
		x = *x.get_ptr_safe();
	auto spec = shareAlt(alt, owner);
	switch (x.type) {
	case ValueType::LIST: {
		auto *l = static_cast<ListObject *>(x.ref.get());
		l->elemSpec = spec;
		if (!(alt->args.size() == 1 && plainScalarSpec(*alt->args[0]))) // plain scalars: the check already proved the fit and there is nothing to attach
			for (const auto &e : l->elements)
				attachElements(e, alt->args, owner);
		break;
	}
	case ValueType::VECTOR: {
		auto *l = static_cast<VectorObject *>(x.ref.get());
		l->elemSpec = spec;
		for (const auto &e : l->elements)
			attachElements(e, alt->args, owner);
		break;
	}
	case ValueType::SET: {
		auto *l = static_cast<SetObject *>(x.ref.get());
		l->elemSpec = spec;
		for (const auto &e : l->elements)
			attachElements(e, alt->args, owner);
		break;
	}
	case ValueType::DICT: {
		auto *d = static_cast<DictObject *>(x.ref.get());
		d->elemSpec = spec;
		const bool plainK = plainScalarSpec(*alt->args[0]), plainV = plainScalarSpec(*alt->args[1]);
		if (!(plainK && plainV))
			for (const auto &kv : d->items) {
				if (!plainK)
					attachElements(kv.first, {alt->args[0]}, owner, false); // a key stays as hashed
				if (!plainV)
					attachElements(kv.second, {alt->args[1]}, owner);
			}
		break;
	}
	case ValueType::TUPLE: {
		const auto &el = static_cast<TupleObject *>(x.ref.get())->elements;
		for (size_t i = 0; i < el.size() && i < alt->args.size(); i++)
			attachElements(el[i], {alt->args[i]}, owner);
		break;
	}
	default:
		break;
	}
}

[[noreturn]] __attribute__((noinline)) static void throwTypeMismatch(const string &what, const std::shared_ptr<TypeSpec> &spec, const Value &v, int line, int col) {
	const Value &shown = v.type == ValueType::REFERENCE && v.get_ptr_safe() ? *v.get_ptr_safe() : v; // the value, not the `@` it came through
	string got = describeValue(shown);
	if (spec->alts.empty() && spec->base == ValueType::INSTANCE && !spec->className.empty() && (shown.type == ValueType::INT || shown.type == ValueType::STRING) && classIsA(classNamed(spec->className), "Enum"))
		got += " (" + (shown.type == ValueType::STRING ? "\"" + shown.asString() + "\"" : std::to_string(shown.iVal)) + ")"; // an enum slot: say which value is not a member
	throw TypeError("Type mismatch for " + what + ": expected " + spec->str() + ", got " + got, line, col);
}

// ruling 7 (2026-12-14): `let a: list[const str] = $b` is a mutable list whose elements are const; the declared element type decides, not the const flag of the source
static void markConstElements(Value &v, const TypeSpec &a) {
	if (a.args.empty())
		return;
	Value *t = &v;
	while (t->type == ValueType::REFERENCE && t->get_ptr_safe() && t->get_ptr_safe() != t)
		t = t->get_ptr_safe();
	if (t->type == ValueType::LIST && a.args[0]->isConst) {
		for (auto &e : static_cast<ListObject *>(t->ref.get())->elements)
			e.isConst = true;
	} else if (t->type == ValueType::DICT && a.args.size() > 1 && a.args[1]->isConst) {
		for (auto &kv : static_cast<DictObject *>(t->ref.get())->items)
			kv.second.isConst = true;
	}
}

static bool sameSpec(const TypeSpec &a, const TypeSpec &b) {
	if (&a == &b)
		return true;
	if (a.base != b.base || a.fw != b.fw || a.isRef != b.isRef || a.isConst != b.isConst || a.variadic != b.variadic || a.className != b.className || a.args.size() != b.args.size() || a.alts.size() != b.alts.size())
		return false;
	for (size_t i = 0; i < a.args.size(); i++)
		if (!sameSpec(*a.args[i], *b.args[i]))
			return false;
	for (size_t i = 0; i < a.alts.size(); i++)
		if (!sameSpec(*a.alts[i], *b.alts[i]))
			return false;
	return true;
}

// a list or dict that was bound to this very type before: every write since was checked, so its elements need no new look (only nested containers do, they can be
// bound to another type through another name)
static bool attachedAs(const Value &v, const TypeSpec &s, const TypeSpec **known = nullptr) { // known: the type of the row before, already compared
	if (v.type != s.base || !s.alts.empty() || s.args.empty() || s.isRef || s.isConst || !s.nativeKind.empty())
		return false;
	const TypeSpec *has = nullptr;
	if (v.type == ValueType::LIST && s.args.size() == 1)
		has = static_cast<ListObject *>(v.ref.get())->elemSpec.get();
	else if (v.type == ValueType::DICT && s.args.size() == 2)
		has = static_cast<DictObject *>(v.ref.get())->elemSpec.get();
	auto flat = [](const TypeSpec &e) {
		if (!e.args.empty() || e.isRef || e.isConst)
			return false;
		for (const auto &a : e.alts)
			if (!a->args.empty() || a->isRef || a->isConst)
				return false;
		return true;
	};
	if (!has || (s.args.size() == 2 && !flat(*s.args[0])) || (!(known && *known == has) && !sameSpec(*has, s)))
		return false;
	if (known)
		*known = has;
	const TypeSpec &el = *s.args.back(), *row = nullptr;
	if (flat(el))
		return true;
	if (v.type == ValueType::LIST) {
		const bool flatRows = el.base == ValueType::LIST && el.args.size() == 1 && flat(*el.args[0]);
		for (const auto &e : static_cast<ListObject *>(v.ref.get())->elements)
			if (!(flatRows && row && e.type == ValueType::LIST && static_cast<ListObject *>(e.ref.get())->elemSpec.get() == row) && !attachedAs(e, el, &row))
				return false;
	} else
		for (const auto &kv : static_cast<DictObject *>(v.ref.get())->items)
			if (!attachedAs(kv.second, el, &row))
				return false;
	return true;
}

const TypeSpec *enforceType(Value &v, const std::shared_ptr<TypeSpec> &spec, const string &what, int line, int col) {
	if (attachedAs(v, *spec))
		return spec.get();
	const TypeSpec *alt = fitSpec(v, *spec, false);
	if (!alt) {
		throwTypeMismatch(what, spec, v, line, col);
	}
	if (alt->base == ValueType::FLOAT && (v.type == ValueType::INT || v.type == ValueType::BIGINT))
		v = Value::Float(v.asFloat()); // same widening as a float() param
	else if (alt->base == ValueType::FIXED && v.type != ValueType::REFERENCE) {
		if (spec->warnPlain && (v.type == ValueType::INT || v.type == ValueType::FLOAT) && !(v.fw & FW_LITERAL))
			printWarning(RuntimeWarning(std::string("a plain ") + (v.type == ValueType::INT ? "int" : "float") + " variable is stored as " + fwName(alt->fw) + " without a cast: write " + fwName(alt->fw) + "(value) (strict mode requires one)", line, col));
		v = toFixedKind(v, alt->fw);
		v.fw &= ~FW_PROMOTE; // the destination's own declared type decides: it widens only when that type has a bigint in it
		if (!spec->alts.empty() && hasBigintAlt(*spec) && !fwIsFloat(alt->fw))
			v.fw |= FW_PROMOTE; // `T | bigint`: this value widens on overflow
	}
	attachSpec(v, alt, spec);
	markConstElements(v, *alt);
	return alt;
}

void checkFitOnly(const Value &v, const std::shared_ptr<TypeSpec> &spec, const string &what, int line, int col) {
	if (!attachedAs(v, *spec) && !fitSpec(v, *spec, false))
		throwTypeMismatch(what, spec, v, line, col);
}

static bool fitsAltUnchanged(const Value &v, const TypeSpec &a) {
	if (v.type != a.base || !a.args.empty() || a.isRef || a.isConst)
		return false;
	if (v.type == ValueType::INSTANCE) {
		if (a.className.empty())
			return true;
		for (auto *m : static_cast<InstanceObject *>(v.ref.get())->klass->mro) // `Module.Class` is left to fitSpec
			if (m->name == a.className)
				return true;
		return false;
	}
	return a.className.empty() && (v.type == ValueType::INT || v.type == ValueType::FLOAT || v.type == ValueType::BOOL || v.type == ValueType::STRING || v.type == ValueType::NONE);
}
bool fitsUnchanged(const Value &v, const TypeSpec &s) {
	if (s.alts.empty())
		return fitsAltUnchanged(v, s);
	if (s.isConst || s.isRef)
		return false;
	for (const auto &a : s.alts)
		if (fitsAltUnchanged(v, *a))
			return true;
	return false;
}

bool typeStays(const ParamSpec &p, const Value &v) { return rop::checkOnly(*p.spec) || attachedAs(v, *p.spec); }
bool paramFits(const ParamSpec &p, const Value &v) { return p.spec->args.empty() ? fitsUnchanged(v, *p.spec) : readInPlace(p, v) && (!rop::checkOnly(*p.spec) || attachedAs(v, *p.spec)); }

bool valueFitsType(const Value &v, const TypeSpec &spec) { return fitSpec(v, spec, false) != nullptr; }
// does a member of the union `spec` hold the value as it is, without a widening? (an overload with such a parameter ranks as an exact match, 27 Dec 2026)
bool valueFitsTypeExact(const Value &v, const TypeSpec &spec) {
	const bool saved = g_exactFit;
	g_exactFit = true;
	const bool r = fitSpec(v, spec, false) != nullptr;
	g_exactFit = saved;
	return r;
}

// a write into a container that was bound to a typed name
static void checkWrite(const std::shared_ptr<TypeSpec> &spec, const vector<std::shared_ptr<TypeSpec>> &allowed, const Value &v, const string &where, int line, int col) {
	for (const auto &s : allowed)
		if (const TypeSpec *alt = fitSpec(v, *s, true)) {
			bool big = false;
			for (const auto &sp : allowed)
				big = big || sp->base == ValueType::BIGINT || hasBigintAlt(*sp);
			widenForSpec(v, alt, big);
			attachSpec(v, alt, spec);
			return;
		}
	throw TypeError("Cannot put " + describeValue(v) + " into " + spec->str() + where, line, col);
}

void checkElementWrite(const Value &container, const Value &elem, int line, int col) {
	const std::shared_ptr<TypeSpec> *spec = nullptr;
	switch (container.type) {
	case ValueType::LIST: spec = &static_cast<ListObject *>(container.ref.get())->elemSpec; break;
	case ValueType::VECTOR: spec = &static_cast<VectorObject *>(container.ref.get())->elemSpec; break;
	case ValueType::SET: spec = &static_cast<SetObject *>(container.ref.get())->elemSpec; break;
	default: return;
	}
	if (*spec)
		checkWrite(*spec, (*spec)->args, elem, "", line, col);
}

void ListRefObject::checkStore(const Value &v, int l, int c) {
	if (auto lst = list.lock(); lst && get_ptr() != deadRefTarget())
		checkElementWrite(Value::FromExisting(lst, ValueType::LIST), v, l, c);
}
void DeclaredRefObject::checkStore(const Value &v, int l, int c) {
	if (declared && !takes(v)) {
		const string &name = static_cast<StringObject *>(owner.get())->value;
		enforceType(const_cast<Value &>(v), declared, "'" + name.substr(name[0] == '@') + "'", l, c); // (an int into a float variable is widened, as in `a = 3`)
	}
}
void declareRef(const Value &ref, const std::shared_ptr<TypeSpec> &spec, const Value &owner) {
	if (ref.type != ValueType::REFERENCE || ref.ref.use_count() != 1)
		return;
	if (auto *r = static_cast<RefObject *>(ref.ref.get())->asDeclared()) {
		r->declared = spec;
		r->owner = owner.ref;
		r->checks = true;
		const ValueType b = spec->base;
		if ((b == ValueType::INT || b == ValueType::FLOAT || b == ValueType::BOOL || b == ValueType::STRING) && spec->isPlain())
			r->fits = b;
	}
}
const std::shared_ptr<TypeSpec> *PropRefObject::declaredSpec() const {
	if (inst && inst->klass)
		for (auto *c : inst->klass->mro)
			if (auto it = c->fieldSpecs.find(name); it != c->fieldSpecs.end())
				return &it->second;
	return nullptr;
}
void PropRefObject::checkStore(const Value &v, int l, int c) { // the rules of `o.f = v`
	Value *t = get_ptr();
	if (t == deadRefTarget())
		return;
	if (t->isLocked && t->type == ValueType::FLOAT && v.type == ValueType::INT)
		const_cast<Value &>(v) = Value::Float((double)v.iVal);
	if (auto *sp = declaredSpec())
		enforceType(const_cast<Value &>(v), *sp, "field '" + name + "'", l, c);
}
bool lockForbids(const Value &ref, const Value &target, const Value &v) {
	if (target.type == ValueType::NOTYPE || target.type == v.type || (target.type == ValueType::BIGINT && v.type == ValueType::INT))
		return false;
	if (target.type == ValueType::INT && v.type == ValueType::BIGINT && ref.type == ValueType::REFERENCE) { // a field declared bigint may hold a small number as an int
		if (ref.fw == FW_REF_BIGINT && !target.isLocked)
			return false;
		if (auto *p = dynamic_cast<PropRefObject *>(ref.ref.get()))
			if (auto *sp = p->declaredSpec())
				return (*sp)->base != ValueType::BIGINT;
	}
	return true;
}
void DictRefObject::checkStore(const Value &v, int l, int c) {
	if (auto d = dict.lock(); d && get_ptr() != deadRefTarget())
		checkDictWrite(Value::FromExisting(d, ValueType::DICT), key, v, l, c);
}
// storing a reference into the very place it refers to (`x = @x`) would make a loop that every reader then follows forever
// `r = @y`: r refers to y's place from here on. A const place makes r const, but only until r is pointed elsewhere (`frozen` tells that apart from `let const r`, which stays where it is)
void pointAgain(Value &slot, const Value &ref, int line, int col) {
	const bool isRef = slot.type == ValueType::REFERENCE;
	if (slot.isConst && !(isRef && slot.frozen))
		throw ConstError(isRef ? "Cannot assign to const reference" : "Cannot assign to const variable", line, col);
	const uint8_t mark = isRef ? slot.fw : 0; // FW_REF_BIGINT belongs to the parameter
	slot = ref;
	slot.fw = mark;
	slot.frozen = ref.isConst;
}

void checkRefLoop(const Value &nv, const Value *dst, int line, int col) {
	const Value *t = &nv;
	for (int i = 0; i < 64 && t && t->type == ValueType::REFERENCE; i++) {
		t = t->get_ptr_safe();
		if (t == dst)
			throw RuntimeError("A reference cannot refer to the place it is stored in", line, col);
	}
}
// a write through a reference value (`@xs[i]`, `@d[k]`): the element type of a typed collection still applies
void checkRefWrite(const Value &ref, const Value &v, int line, int col) {
	if (!refTakes(ref, v))
		static_cast<RefObject *>(ref.ref.get())->checkStore(v, line, col);
}

void checkDictWrite(const Value &dict, const Value &key, const Value &val, int line, int col) {
	if (dict.type != ValueType::DICT)
		return;
	const auto &spec = static_cast<DictObject *>(dict.ref.get())->elemSpec;
	if (!spec)
		return;
	checkWrite(spec, {spec->args[0]}, key, " as a key", line, col);
	checkWrite(spec, {spec->args[1]}, val, " as a value", line, col);
}

// ---- quickening: see the OP_Q_* comment in objects.hpp ----
size_t operandBytes(const std::vector<uint8_t> &code, size_t i); // assembler.cpp
static bool isQuickArith(uint8_t op) {
	return op == (uint8_t)OpCode::OP_ADD || op == (uint8_t)OpCode::OP_SUB || op == (uint8_t)OpCode::OP_MUL || op == (uint8_t)OpCode::OP_MOD;
}
static bool isQuickCmp(uint8_t op) {
	return op == (uint8_t)OpCode::OP_LT || op == (uint8_t)OpCode::OP_LTE || op == (uint8_t)OpCode::OP_GT || op == (uint8_t)OpCode::OP_GTE ||
			 op == (uint8_t)OpCode::OP_STRICT_EQ || op == (uint8_t)OpCode::OP_STRICT_NEQ;
}
void quickenChunk(Chunk &c) {
	if (c.quickened)
		return;
	c.quickened = true;
	for (const Value &k : c.constants)
		if (k.type == ValueType::FUNCTION && k.ref)
			if (Chunk *fc = static_cast<FunctionObject *>(k.ref.get())->chunk)
				quickenChunk(*fc);
	std::vector<uint8_t> &code = c.code;
	const size_t N = code.size();
	if (c.lines.size() != N)
		return;
	// instruction start offsets
	std::vector<size_t> starts;
	for (size_t i = 0; i < N; i += 1 + operandBytes(code, i))
		starts.push_back(i);
	if (starts.empty() || starts.back() + 1 + operandBytes(code, starts.back()) > N)
		return; // truncated: leave it alone
	auto opAt = [&](size_t idx) -> int { return idx < starts.size() ? code[starts[idx]] : -1; };
	const int GL = (int)OpCode::OP_GET_LOCAL, KONST = (int)OpCode::OP_CONSTANT, PJIF = (int)OpCode::OP_POP_JUMP_IF_FALSE;
	const int SC = (int)OpCode::OP_SHALLOW_COPY, CT = (int)OpCode::OP_CHECK_TYPE, SLP = (int)OpCode::OP_SET_LOCAL_POP;
	std::vector<uint8_t> orig;
	auto rewrite = [&](size_t idx, OpCode q) {
		if (orig.empty())
			orig.assign(N, 0);
		orig[starts[idx]] = code[starts[idx]];
		code[starts[idx]] = (uint8_t)q;
	};
	for (size_t i = 0; i < starts.size();) {
		const int a = opAt(i), b = opAt(i + 1), d = opAt(i + 2), e = opAt(i + 3), f = opAt(i + 4);
		size_t take = 1;
		if (a == GL && (b == GL || b == KONST) && d >= 0 && (isQuickArith((uint8_t)d) || isQuickCmp((uint8_t)d))) {
			if (isQuickCmp((uint8_t)d) && e == PJIF) {
				rewrite(i, b == GL ? OpCode::OP_Q_LL_CMPJ : OpCode::OP_Q_LK_CMPJ);
				take = 4;
			} else {
				rewrite(i, b == GL ? OpCode::OP_Q_LL_BIN : OpCode::OP_Q_LK_BIN);
				take = 3;
			}
		} else if (a == GL && b == GL) {
			// GL GL K BIN: let the second GL start an LK fusion
			const int g = opAt(i + 4);
			bool next = (d == KONST || d == GL) && e >= 0 && (isQuickArith((uint8_t)e) || isQuickCmp((uint8_t)e));
			(void)g;
			if (!next) {
				rewrite(i, OpCode::OP_Q_GET2);
				take = 2;
			}
		} else if (a == (int)OpCode::OP_ADD || a == (int)OpCode::OP_SUB || a == (int)OpCode::OP_MUL) {
			if (b == SC && d == SLP) {
				rewrite(i, OpCode::OP_Q_BIN_SC_SLP);
				take = 3;
			} else if (b == SC && d == CT && e == SLP) {
				rewrite(i, OpCode::OP_Q_BIN_SC_CT_SLP);
				take = 4;
			}
		} else if (isQuickCmp((uint8_t)a) && b == PJIF) {
			rewrite(i, OpCode::OP_Q_CMPJ);
			take = 2;
		} else if (a == SC && b == SLP) {
			rewrite(i, OpCode::OP_Q_SC_SLP);
			take = 2;
		} else if (a == SC && b == CT && d == SLP) {
			rewrite(i, OpCode::OP_Q_SC_CT_SLP);
			take = 3;
		} else if (a == (int)OpCode::OP_POP && b == (int)OpCode::OP_LOOP) {
			rewrite(i, OpCode::OP_Q_POP_LOOP);
			take = 2;
		} else if (a == (int)OpCode::OP_GET_VAR && b == (int)OpCode::OP_CALL) {
			rewrite(i, OpCode::OP_Q_GETVAR_CALL);
			take = 2;
		}
		(void)f;
		i += take;
	}
	c.quickOrig = std::move(orig);
}

// generics 6: `x is list[int]`. The VM keeps no element types, so the test looks at the elements (O(n), only for this form): true when the value is such a container and
// every element fits, exactly (an int is not a float, a bigint is not an int8). An empty container passes no element type (an empty list proves nothing: the strict native
// backend knows the type of a list by the alternative that holds it, so `[]` would be every `list[T]` there; "not a `list[T]`" is the same on every backend and keeps the narrowing sound).
static bool exactFit(const Value &v0, const TypeSpec &s) {
	const Value &v = (v0.type == ValueType::REFERENCE && v0.get_ptr_safe()) ? *v0.get_ptr_safe() : v0;
	if (!s.alts.empty()) {
		for (const auto &a : s.alts)
			if (exactFit(v, *a)) return true;
		return false;
	}
	auto all = [&](const auto &el, const TypeSpec &e) {
		if (el.empty()) return false;
		for (const auto &x : el)
			if (!exactFit(x, e)) return false;
		return true;
	};
	switch (s.base) {
	case ValueType::NOTYPE: return true;
	case ValueType::INT: return v.type == ValueType::INT || v.type == ValueType::BIGINT; // as `x is int`
	case ValueType::BIGINT: return v.type == ValueType::BIGINT;
	case ValueType::FLOAT: return v.type == ValueType::FLOAT;
	case ValueType::BOOL: return v.type == ValueType::BOOL;
	case ValueType::STRING: return v.type == ValueType::STRING;
	case ValueType::NONE: return v.type == ValueType::NONE;
	case ValueType::BYTES: return v.type == ValueType::BYTES;
	case ValueType::RANGE: return v.type == ValueType::RANGE;
	case ValueType::FIXED: return v.type == ValueType::FIXED && fwKind(v) == s.fw;
	case ValueType::LIST: return v.type == ValueType::LIST && (s.args.empty() || all(static_cast<ListObject *>(v.ref.get())->elements, *s.args[0]));
	case ValueType::VECTOR: return v.type == ValueType::VECTOR && (s.args.empty() || all(static_cast<VectorObject *>(v.ref.get())->elements, *s.args[0]));
	case ValueType::SET: return v.type == ValueType::SET && (s.args.empty() || all(static_cast<SetObject *>(v.ref.get())->elements, *s.args[0]));
	case ValueType::TUPLE: {
		if (v.type != ValueType::TUPLE) return false;
		const auto &el = static_cast<TupleObject *>(v.ref.get())->elements;
		if (s.args.empty()) return true;
		if (s.variadic) return all(el, *s.args[0]);
		if (el.size() != s.args.size()) return false;
		for (size_t i = 0; i < el.size(); i++)
			if (!exactFit(el[i], *s.args[i])) return false;
		return true;
	}
	case ValueType::DICT:
		if (v.type != ValueType::DICT) return false;
		if (s.args.size() != 2) return true;
		if (static_cast<DictObject *>(v.ref.get())->items.empty()) return false;
		for (const auto &kv : static_cast<DictObject *>(v.ref.get())->items)
			if (!exactFit(kv.first, *s.args[0]) || !exactFit(kv.second, *s.args[1])) return false;
		return true;
	case ValueType::INSTANCE: {
		if (v.type != ValueType::INSTANCE) return false;
		auto *k = static_cast<InstanceObject *>(v.ref.get())->klass;
		const size_t cdot = s.className.rfind('.');
		const string cname = cdot == string::npos ? s.className : s.className.substr(cdot + 1);
		if (cname.empty() || cname == "object") return true;
		for (auto *m : k->mro)
			if (m->name == cname) return true;
		return k->name == cname;
	}
	default: return false;
	}
}
namespace ylang_tt {
bool valueIsSpecText(const Value &v, const char *text) {
	static std::mutex mu;
	static std::unordered_map<std::string, std::shared_ptr<TypeSpec>> cache;
	std::shared_ptr<TypeSpec> sp;
	{
		std::lock_guard<std::mutex> g(mu);
		auto &slot = cache[text];
		if (!slot) slot = parseTypeSpecText(text);
		sp = slot;
	}
	return exactFit(v, *sp);
}
} // namespace ylang_tt
