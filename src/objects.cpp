#include "ylang/objects.hpp"
#include "ylang/fixed.hpp"
#include <exception>
#include <iostream>
#include <new>
#include <set>
#ifdef __GLIBC__
#include <malloc.h>
#endif
// Out of memory where nothing can catch it (a destructor, the last handler of a task, a native program) ends in a message, not in an abort.
static std::terminate_handler gOldTerminate;
static const char kNoMemory[] = "error[MemoryError]: out of memory\n\nProgram crashed: error code -3600000, process exit status 1\n";
static void noMemory() {
	try {
		if (std::exception_ptr e = std::current_exception()) std::rethrow_exception(e);
	} catch (const std::bad_alloc &) {
		std::cout.flush();
		fflush(stdout);
		fputs(kNoMemory, stderr);
		std::_Exit(1);
	} catch (...) {}
	gOldTerminate();
}
#ifdef _WIN32
// Windows gives a stack its memory page by page. A page it cannot give ends the process as a "stack overflow", far from the end of the
// stack: that is missing memory too. Almost no stack is left here, so the message goes out directly and before the program's own output.
static LONG CALLBACK stackPageMissing(EXCEPTION_POINTERS *e) {
	const EXCEPTION_RECORD *r = e->ExceptionRecord;
	ULONG_PTR low, high;
	if (r->ExceptionCode != EXCEPTION_STACK_OVERFLOW || r->NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;
	GetCurrentThreadStackLimits(&low, &high);
	static bool again = false;
	if (!again) {
		if (r->ExceptionInformation[1] < low + (64 << 10)) return EXCEPTION_CONTINUE_SEARCH; // the stack is full: a real overflow
		again = true;
		DWORD n;
		WriteFile(GetStdHandle(STD_ERROR_HANDLE), kNoMemory, sizeof kNoMemory - 1, &n, nullptr);
		std::cout.flush();
	}
	TerminateProcess(GetCurrentProcess(), 1);
	return EXCEPTION_CONTINUE_SEARCH;
}
#endif
void tuneAllocator() {
	gOldTerminate = std::set_terminate(noMemory);
#ifdef _WIN32
	AddVectoredExceptionHandler(1, stackPageMissing);
#endif
#ifdef __GLIBC__
	// glibc gives the top of the heap back to the system after every big free and gets it again page by page: freeing and making a
	// big structure in a loop spent half its time there (D213). Up to 256 MB stay with the process instead.
	mallopt(M_TRIM_THRESHOLD, 256 << 20);
	mallopt(M_TOP_PAD, 1 << 20);
	mallopt(M_MMAP_THRESHOLD, 32 << 20);
#endif
}

void enableColors() {
#ifdef _WIN32
	static const UINT oldOut = GetConsoleOutputCP(), oldIn = GetConsoleCP();
	SetConsoleOutputCP(CP_UTF8);
	SetConsoleCP(CP_UTF8);
	static const int back = std::atexit([] { SetConsoleOutputCP(oldOut); SetConsoleCP(oldIn); }); // the console window lives on after the program
	(void)back;
	HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
	DWORD dwMode = 0;
	if (GetConsoleMode(hOut, &dwMode)) {
		dwMode |= ENABLE_VIRTUAL_TERMINAL_PROCESSING;
		SetConsoleMode(hOut, dwMode);
	}
#endif // _WIN32
}


// the inner containers of a const container are shared by a shallow copy: keep them const there too,
// so the copy cannot be used to change what the const name still reaches
bool isSharedMutable(const Value &e) {
	return e.type == ValueType::LIST || e.type == ValueType::BYTES || e.type == ValueType::DICT || e.type == ValueType::SET || e.type == ValueType::VECTOR || e.type == ValueType::STRING || e.type == ValueType::INSTANCE;
}
std::function<bool(const Value &, std::string &)> instanceTextHook;
std::function<bool(const Value &, std::string &)> instanceInspectHook;
TaskCtx *taskCtxInit() { return g_taskCtx = new TaskCtx; }
YLANG_VM_TLS bool g_cloneDunders = false;
YLANG_VM_TLS bool g_shareInstances = false;
bool (*instanceCloneHook)(const Value &, Value &) = nullptr;
YLANG_VM_TLS bool g_transferCopy = false;
bool (*transferHook)(const Value &, Value &) = nullptr;
static std::string instanceText(const Value &v) {
	auto *inst = static_cast<InstanceObject *>(v.ref.get());
	int &depth = g_hot.instTextDepth;
	std::string out;
	if (instanceTextHook) {
		if (depth > 100)
			throw RecursionError("__display__ calls itself without end (the object is converted to text inside its own __display__)", 0, 0);
		struct Guard {
			Guard() { g_hot.instTextDepth++; }
			~Guard() { g_hot.instTextDepth--; }
		} guard;
		if (instanceTextHook(v, out))
			return out;
	}
	return "<" + inst->klass->name + " instance>";
}

// Copying a dict or set keeps its order: the table iterates in insertion order and its copy constructor keeps it.
template <class C> static C sameOrderCopy(const C &src) { return src; }
Value shallowCopy(const Value &v) {
	switch (v.type) {
	case ValueType::BYTES: return Value::Bytes(static_cast<BytesObject *>(v.ref.get())->data);
	case ValueType::LIST: {
		auto *oldObj = static_cast<ListObject *>(v.ref.get());
		Value out = Value::List(oldObj->elements);
		if (oldObj->elemSpec && !oldObj->elemSpec->args.empty() && oldObj->elemSpec->args[0]->nativeKind == "stack_array") { // a matrix (D191): the rows are values, copied with it
			for (auto &row : static_cast<ListObject *>(out.ref.get())->elements) {
				row.isConst = false; // the copy of a const matrix is as free as the copy of a const list of numbers
				row = shallowCopy(row);
			}
		} else if (v.isConst)
			for (auto &e : static_cast<ListObject *>(out.ref.get())->elements)
				if (isSharedMutable(e))
					e.isConst = true;
		return out;
	}
	case ValueType::SET: {
		auto *oldObj = static_cast<SetObject *>(v.ref.get());
		Value out = Value::Set({});
		static_cast<SetObject *>(out.ref.get())->elements = sameOrderCopy(oldObj->elements);
		return out;
	}
	case ValueType::TUPLE: {
		auto *oldObj = static_cast<TupleObject *>(v.ref.get());
		return Value::Tuple(oldObj->elements);
	}
	case ValueType::DICT: {
		auto *oldObj = static_cast<DictObject *>(v.ref.get());
		if (oldObj->isModule)
			throw TypeError("an imported module cannot be copied or passed as a value (the only alias is `let const alias = @module`)", 0, 0);
		Value out = Value::Dict({}, v.ref->typeLocked);
		static_cast<DictObject *>(out.ref.get())->items = sameOrderCopy(oldObj->items);
		if (v.isConst)
			for (auto &kv : static_cast<DictObject *>(out.ref.get())->items)
				if (isSharedMutable(kv.second))
					kv.second.isConst = true;
		return out;
	}
	case ValueType::VECTOR: {
		auto *oldObj = static_cast<VectorObject *>(v.ref.get());
		return Value::Vector(oldObj->elements);
	}
	case ValueType::STRING: // strings are mutable in place, so `let t = s` must not alias s
		return Value::String(static_cast<StringObject *>(v.ref.get())->value);
	default:
		return v;
	}
}


Value weakValue(const std::shared_ptr<HeapObject> &instance) {
	auto cell = std::make_shared<WeakCell>();
	cell->target = std::static_pointer_cast<InstanceObject>(instance);
	Value v;
	v.type = ValueType::NONE;
	v.ref = cell;
	return v;
}
Value weakResolveSlow(const Value &slot) {
	auto *c = dynamic_cast<WeakCell *>(slot.ref.get());
	if (!c)
		return slot;
	auto t = c->target.lock();
	if (!t)
		return Value::None();
	Value r;
	r.type = ValueType::INSTANCE;
	r.ref = t;
	return r;
}
// the weak slots of the copies made by one `$` copy: the target may be copied later in the walk, so they are settled when the top-level copy is done
struct WeakFix { std::shared_ptr<InstanceObject> holder; string field; std::shared_ptr<InstanceObject> target; };
static thread_local std::vector<WeakFix> *g_weakFix = nullptr;
// instances already copied by this deepCopy call: a cycle (node.next = node) copies to a cycle
static Value deepCopyImpl(const Value &v, std::unordered_map<const HeapObject *, Value> &memo);
Value deepCopy(const Value &v) {
	std::unordered_map<const HeapObject *, Value> memo;
	std::vector<WeakFix> fixes;
	auto *outer = g_weakFix;
	g_weakFix = &fixes;
	Value r;
	try {
		r = deepCopyImpl(v, memo);
	} catch (...) {
		g_weakFix = outer;
		throw;
	}
	g_weakFix = outer;
	// a weak field of a copy points at the copy of its target when that was copied too; otherwise (a `$` copy) at the original, (a task transfer) at nothing
	for (auto &f : fixes) {
		auto it = memo.find(f.target.get());
		if (it != memo.end())
			f.holder->fields[f.field] = weakValue(it->second.ref);
		else if (!g_transferCopy)
			f.holder->fields[f.field] = weakValue(f.target);
	}
	return r;
}
static Value deepCopyImpl(const Value &src, std::unordered_map<const HeapObject *, Value> &memo) {
	NestGuard nestGuard;
	// a __clone__ met on the way is user code: it may change or empty the containers being copied. So this copy keeps
	// the object alive, lists are walked by index and sets, dicts and fields from a snapshot (never by a live iterator)
	const Value v = src;
	auto deepCopy = [&](const Value &x) { return deepCopyImpl(x, memo); };
	// a `$` copy is fully mutable: what it holds in a tuple/list/dict is not const just because the original was
	auto element = [&](const Value &x) {
		Value c = deepCopyImpl(x, memo);
		if (g_cloneDunders) {
			c.isConst = false;
			c.isLocked = false;
		}
		return c;
	};
	Value out;
	if (v.type == ValueType::INT || v.type == ValueType::FLOAT ||
		 v.type == ValueType::BOOL || v.type == ValueType::FIXED) {
		return v;
	}
	if (g_transferCopy && transferHook && (v.type == ValueType::INSTANCE || v.type == ValueType::FUNCTION)) {
		Value handled;
		if (transferHook(v, handled))
			return handled;
	}
	switch (v.type) {
	case ValueType::REFERENCE: // a copy holds the value, not a handle on the original
		if (Value *target = v.get_ptr_safe())
			return deepCopy(*target);
		return v;
	case ValueType::TUPLE: {
		std::vector<Value> copied;
		for (const auto &el : static_cast<TupleObject *>(v.ref.get())->elements)
			copied.push_back(element(el));
		out = Value::Tuple(copied); // (marks every element const)
		if (g_cloneDunders)
			for (auto &el : static_cast<TupleObject *>(out.ref.get())->elements)
				el.isConst = copied[&el - &static_cast<TupleObject *>(out.ref.get())->elements[0]].isConst;
		break;
	}
	case ValueType::INSTANCE: {
		if (g_shareInstances)
			return v;
		auto *old = static_cast<InstanceObject *>(v.ref.get());
		auto found = memo.find(old);
		if (found != memo.end())
			return found->second;
		if (g_cloneDunders && instanceCloneHook) {
			Value cloned;
			if (instanceCloneHook(v, cloned)) {
				memo[old] = cloned;
				return cloned;
			}
		}
		auto fresh = std::make_shared<InstanceObject>(old->klass);
		fresh->klassHold = old->klassHold;
		out = v;
		out.ref = fresh;
		memo[old] = out;
		std::vector<std::pair<string, Value>> snap = orderedFields(old); // declaration order, base classes first: the same on every platform (an unordered_map's order is not)
		for (const auto &kv : snap) {
			auto raw = old->fields.find(kv.first);
			if (raw != old->fields.end() && raw->second.type == ValueType::NONE && raw->second.ref) { // a weak slot (orderedFields resolved it)
				fresh->fields[kv.first] = Value::None();
				if (kv.second.type == ValueType::INSTANCE && g_weakFix)
					g_weakFix->push_back({std::static_pointer_cast<InstanceObject>(out.ref), kv.first, std::static_pointer_cast<InstanceObject>(kv.second.ref)});
				continue;
			}
			fresh->fields[kv.first] = deepCopy(kv.second);
		}
		break;
	}
	case ValueType::STRING:
		out = Value::String(static_cast<StringObject *>(v.ref.get())->value);
		break;
	case ValueType::BYTES:
		out = Value::Bytes(static_cast<BytesObject *>(v.ref.get())->data);
		break;
	case ValueType::LIST: {
		auto *oldList = static_cast<ListObject *>(v.ref.get());
		auto found = memo.find(oldList);
		if (found != memo.end())
			return found->second;
		out = Value::List(std::vector<Value>{});
		memo[oldList] = out; // registered before the elements are copied: `l.append(l)` copies to a cycle
		auto *fresh = static_cast<ListObject *>(out.ref.get());
		for (size_t i = 0; i < oldList->elements.size(); i++) {
			Value el = oldList->elements[i];
			fresh->elements.push_back(element(el));
		}
		break;
	}
	case ValueType::BIGINT: {
		auto *oldBig = static_cast<BigIntObject *>(v.ref.get());
		out = Value::BigInt(oldBig->chunks, oldBig->isNegative);
		break;
	}
	case ValueType::SET: {
		auto *oldSet = static_cast<SetObject *>(v.ref.get());
		ValueSet copied;
		std::vector<Value> snap(oldSet->elements.begin(), oldSet->elements.end()); // a __clone__ may change the set
		for (auto &x : snap) {
			Value c = deepCopy(x);
			copied.insert(c);
		}
		out = Value::Set({});
		static_cast<SetObject *>(out.ref.get())->elements = std::move(copied);
		break;
	}
	case ValueType::DICT: {
		auto *oldDict = static_cast<DictObject *>(v.ref.get());
		auto found = memo.find(oldDict);
		if (found != memo.end())
			return found->second;
		out = Value::Dict({}, v.ref->typeLocked);
		memo[oldDict] = out; // a dict holding itself copies to a cycle
		auto *fresh = static_cast<DictObject *>(out.ref.get());
		std::vector<std::pair<Value, Value>> snap(oldDict->items.begin(), oldDict->items.end());
		for (auto &kv : snap)
			fresh->items[deepCopy(kv.first)] = element(kv.second);
		break;
	}
	case ValueType::VECTOR: {
		auto *vec = static_cast<VectorObject *>(v.ref.get());
		std::vector<Value> copied;
		copied.reserve(vec->elements.size());
		for (size_t i = 0; i < vec->elements.size(); i++) {
			Value el = vec->elements[i];
			copied.push_back(deepCopy(el));
		}
		out = Value::Vector(copied);
		break;
	}
	default:
		out = v;
		break;
	}
	return out;
}


Value applyCopy(const Value &v, CopyMode mode) {
	switch (mode) {
	case CopyMode::REF:
		return v;
	case CopyMode::DEEP:
		return deepCopy(v);
	case CopyMode::SHALLOW:
	default:
		return shallowCopy(v);
	}
}


void printValue(const Value &shown, std::unordered_set<const HeapObject *> &seen, bool quoteStrings, Inspector *inspect) {
	NestGuard nestGuard;
	const Value v = shown; // a copy keeps the object alive: an element's __to_string__ is user code and may empty the container that holds `shown`
	bool isContainer =
		(v.type == ValueType::LIST || v.type == ValueType::SET ||
			v.type == ValueType::VECTOR || v.type == ValueType::DICT);
	if (isContainer && v.ref && seen.count(v.ref.get())) {
		std::cout << "<self>";
		return;
	}
	if (v.type == ValueType::INSTANCE && inspect) {
		std::string custom = (*inspect)(v);
		if (!custom.empty()) {
			std::cout << custom;
			return;
		}
	}
	if (isContainer && v.ref)
		seen.insert(v.ref.get());
	switch (v.type) {
	case ValueType::INT:
		std::cout << v.asInt();
		break;
	case ValueType::FLOAT:
		std::cout << formatNumber(v.asFloat());
		break;
	case ValueType::FIXED:
		std::cout << fixedToString(v);
		break;
	case ValueType::BOOL:
		std::cout << (v.asBool() ? "true" : "false");
		break;
	case ValueType::NONE:
		std::cout << "None";
		break;
	case ValueType::NOTYPE:
		std::cout << "NoType";
		break;
	case ValueType::CLASS:
		std::cout << static_cast<ClassObject *>(v.ref.get())->toString();
		break;
	case ValueType::STRING:
		if (quoteStrings)
			std::cout << "\"" << v.asString() << "\"";
		else
			std::cout << v.asString();
		break;
	case ValueType::BYTES:
		std::cout << bytesRepr(static_cast<BytesObject *>(v.ref.get())->data);
		break;
	case ValueType::LIST: {
		auto *list = static_cast<ListObject *>(v.ref.get());
		std::cout << "[";
		for (size_t i = 0; i < list->elements.size(); i++) {
			printValue(list->elements[i], seen, true, inspect);
			if (i + 1 < list->elements.size())
				std::cout << ", ";
		}
		std::cout << "]";
		break;
	}
	case ValueType::RANGE: {
		std::cout << valueToString(v);
		break;
	}
	case ValueType::SET: {
		auto *s = static_cast<SetObject *>(v.ref.get());
		if (s->elements.empty()) {
			std::cout << "{,}";
			break;
		}
		std::cout << "{";
		// a copy: an element's __to_string__ is user code and may change the set, which would invalidate the iteration
		std::vector<Value> snap(s->elements.begin(), s->elements.end());
		for (size_t i = 0; i < snap.size(); i++) {
			printValue(snap[i], seen, true, inspect);
			if (i + 1 < snap.size())
				std::cout << ", ";
		}
		std::cout << "}";
		break;
	}
	case ValueType::TUPLE: {
		auto *t = static_cast<TupleObject *>(v.ref.get());
		if (t->elements.empty()) {
			std::cout << "()";
			break;
		}
		std::cout << "(";
		for (size_t i = 0; i < t->elements.size(); i++) {
			printValue(t->elements[i], seen, true, inspect);
			if (i + 1 < t->elements.size())
				std::cout << ", ";
			else if (t->elements.size() == 1)
				std::cout << ",";
		}
		std::cout << ")";
		break;
	}
	case ValueType::DICT: {
		auto *dict = static_cast<DictObject *>(v.ref.get());
		dict->refreshModuleAll();
		if (dict->items.empty()) {
			std::cout << "{:}";
			break;
		}
		std::cout << "{";
		// a copy: __to_string__ of a key or value is user code and may change the dict, which would invalidate the iteration
		std::vector<std::pair<Value, Value>> snap(dict->items.begin(), dict->items.end());
		for (size_t i = 0; i < snap.size(); i++) {
			printValue(snap[i].first, seen, true, inspect);
			std::cout << " : ";
			printValue(snap[i].second, seen, true, inspect);
			if (i + 1 < snap.size())
				std::cout << ", ";
		}
		std::cout << "}";
		break;
	}
	case ValueType::PAIRED: {
		auto *pair = static_cast<PairedObject *>(v.ref.get());
		std::cout << "<Paired Object at " << &pair << ">";
		break;
	}
	case ValueType::FILE: {
		auto *f = static_cast<FileObject *>(v.ref.get());
		std::cout << "<File at path: '" << f->path << "' >";
		break;
	}
	case ValueType::VECTOR: {
		std::cout << valueToString(v);
		break;
	}
	case ValueType::BIGINT: {
		auto *big = static_cast<BigIntObject *>(v.ref.get());
		std::cout << bigIntToString(big);
		break;
	}
	case ValueType::REFERENCE: {
		std::cout << valueToString(*(v.get_ptr_safe()));
		break;
	}
	case ValueType::FUNCTION: {
		const string &fname = static_cast<FunctionObject *>(v.ref.get())->name;
		std::cout << "<function" << (fname.empty() ? "" : " " + fname) << ">";
		break;
	}
	case ValueType::NATIVE_FUNCTION: {
		auto &held = static_cast<NativeFunctionObject *>(v.ref.get())->held;
		if (!static_cast<NativeFunctionObject *>(v.ref.get())->name.empty())
			std::cout << "<function " << static_cast<NativeFunctionObject *>(v.ref.get())->name << ">";
		else if (held.size() == 2 && held[0].type == ValueType::INSTANCE && held[1].type == ValueType::FUNCTION) // `obj.method` read without calling it
			std::cout << "<bound method " << static_cast<InstanceObject *>(held[0].ref.get())->klass->name << "." << static_cast<FunctionObject *>(held[1].ref.get())->name << ">";
		else
			std::cout << "<native function>";
		break;
	}

	case ValueType::INSTANCE:
		std::cout << instanceText(v);
		break;
	case ValueType::SLICE: {
		auto *sl = static_cast<SliceObject *>(v.ref.get());
		auto part = [](const Value &x) { return x.type == ValueType::NOTYPE || x.type == ValueType::NONE ? string() : valueToString(x); };
		std::cout << "<slice " << part(sl->start) << ":" << part(sl->end) << (part(sl->step).empty() ? "" : ":" + part(sl->step)) << ">";
		break;
	}
	default:
		std::cout << "<Object at " << v.ref << ">";
		break;
	}
	if (isContainer && v.ref) // only an enclosing container is a cycle; the same list twice side by side is not
		seen.erase(v.ref.get());
}


void printValue(const Value &v) {
	std::unordered_set<const HeapObject *> seen;
	printValue(v, seen, false);
}


bool BigIntObject::operator<(const BigIntObject &other) const {
		if (isNegative != other.isNegative)
			return isNegative;
		if (chunks.size() != other.chunks.size())
			return isNegative ? chunks.size() > other.chunks.size()
									: chunks.size() < other.chunks.size();
		for (int i = (int)chunks.size() - 1; i >= 0; i--) {
			if (chunks[i] != other.chunks[i])
				return isNegative ? chunks[i] > other.chunks[i]
										: chunks[i] < other.chunks[i];
		}
		return false;
	}

BigIntObject BigIntObject::absAdd(const BigIntObject &other) const {
		std::vector<uint32_t> res;
		uint64_t carry = 0;
		size_t n = std::max(chunks.size(), other.chunks.size());
		res.reserve(n + 1);
		for (size_t i = 0; i < n || carry; i++) {
			uint64_t sum = carry + (i < chunks.size() ? chunks[i] : 0) +
								(i < other.chunks.size() ? other.chunks[i] : 0);
			res.push_back((uint32_t)(sum & 0xFFFFFFFF));
			carry = sum >> 32;
		}
		return BigIntObject(res, false);
	}

BigIntObject BigIntObject::absSub(const BigIntObject &other) const {
		std::vector<uint32_t> res;
		int64_t borrow = 0;
		size_t n = chunks.size();
		res.reserve(n);
		for (size_t i = 0; i < n; i++) {
			int64_t sub = (int64_t)chunks[i] -
							  (i < other.chunks.size() ? other.chunks[i] : 0) - borrow;
			if (sub < 0) {
				sub += 4294967296LL;
				borrow = 1;
			} else
				borrow = 0;
			res.push_back((uint32_t)sub);
		}
		return BigIntObject(res, false);
	}

BigIntObject BigIntObject::operator+(const BigIntObject &other) const {
		if (isNegative == other.isNegative) {
			BigIntObject res = absAdd(other);
			res.isNegative = isNegative;
			return res;
		} else {
			if (absLess(other)) {
				BigIntObject res = other.absSub(*this);
				res.isNegative = other.isNegative;
				return res;
			} else {
				BigIntObject res = absSub(other);
				res.isNegative = isNegative;
				return res;
			}
		}
	}

BigIntObject BigIntObject::operator-(const BigIntObject &other) const {
		if (isNegative != other.isNegative) {
			BigIntObject res = absAdd(other);
			res.isNegative = isNegative;
			return res;
		} else {
			if (absLess(other)) {
				BigIntObject res = other.absSub(*this);
				res.isNegative = !isNegative;
				return res;
			} else {
				BigIntObject res = absSub(other);
				res.isNegative = isNegative;
				return res;
			}
		}
	}

std::vector<uint32_t> BigIntObject::karatsubaMul(const std::vector<uint32_t> &A, const std::vector<uint32_t> &B) {
		if (A.size() < 32 || B.size() < 32) {
			size_t n = A.size(), m = B.size();
			if (n == 0 || m == 0)
				return {0};
			std::vector<uint32_t> res(n + m, 0);
			for (size_t i = 0; i < n; i++) {
				uint64_t carry = 0;
				for (size_t j = 0; j < m; j++) {
					uint64_t prod = (uint64_t)A[i] * B[j] + res[i + j] + carry;
					res[i + j] = (uint32_t)(prod & 0xFFFFFFFF);
					carry = prod >> 32;
				}
				res[i + m] += (uint32_t)carry;
			}
			while (res.size() > 1 && res.back() == 0)
				res.pop_back();
			return res;
		}

		size_t m = std::max(A.size(), B.size());
		size_t k = m / 2;

		std::vector<uint32_t> A_0(A.begin(), A.begin() + std::min(A.size(), k));
		std::vector<uint32_t> A_1(A.begin() + std::min(A.size(), k), A.end());
		if (A_1.empty())
			A_1.push_back(0);
		if (A_0.empty())
			A_0.push_back(0);

		std::vector<uint32_t> B_0(B.begin(), B.begin() + std::min(B.size(), k));
		std::vector<uint32_t> B_1(B.begin() + std::min(B.size(), k), B.end());
		if (B_1.empty())
			B_1.push_back(0);
		if (B_0.empty())
			B_0.push_back(0);

		std::vector<uint32_t> Z_2 = karatsubaMul(A_1, B_1);
		std::vector<uint32_t> Z_0 = karatsubaMul(A_0, B_0);

		BigIntObject a0(A_0, false), a1(A_1, false);
		BigIntObject b0(B_0, false), b1(B_1, false);
		BigIntObject sumA = a0.absAdd(a1);
		BigIntObject sumB = b0.absAdd(b1);

		std::vector<uint32_t> Z_1 = karatsubaMul(sumA.chunks, sumB.chunks);

		BigIntObject z1(Z_1, false), z2(Z_2, false), z0(Z_0, false);
		z1 = z1.absSub(z2).absSub(z0);

		BigIntObject res(Z_0, false);
		BigIntObject z1_shifted = z1;
		if (!(z1_shifted.chunks.size() == 1 && z1_shifted.chunks[0] == 0)) {
			z1_shifted.chunks.insert(z1_shifted.chunks.begin(), k, 0);
			res = res.absAdd(z1_shifted);
		}

		BigIntObject z2_shifted = z2;
		if (!(z2_shifted.chunks.size() == 1 && z2_shifted.chunks[0] == 0)) {
			z2_shifted.chunks.insert(z2_shifted.chunks.begin(), 2 * k, 0);
			res = res.absAdd(z2_shifted);
		}

		return res.chunks;
	}

std::pair<BigIntObject, BigIntObject> BigIntObject::divMod(const BigIntObject &other) const {
		if (other.chunks.size() == 1 && other.chunks[0] == 0)
			throw std::runtime_error("Divide by zero");
		if (absLess(other))
			return {BigIntObject(0), *this};
		const std::vector<uint32_t> &d = other.chunks;
		const size_t n = d.size(), m = chunks.size() - n;
		std::vector<uint32_t> q(m + 1), r(n);
		if (n == 1) {
			uint64_t rem = 0;
			for (size_t i = chunks.size(); i-- > 0;) {
				uint64_t cur = rem << 32 | chunks[i];
				q[i] = (uint32_t)(cur / d[0]);
				rem = cur % d[0];
			}
			r[0] = (uint32_t)rem;
		} else { // Knuth's algorithm D: the divisor is shifted until its top bit is set, so a quotient digit estimated from two digits is at most 2 too large
			const int sh = __builtin_clz(d.back());
			auto shifted = [sh](const std::vector<uint32_t> &x, size_t i) { return (uint32_t)(((uint64_t)x[i] << 32 | (i ? x[i - 1] : 0)) >> (32 - sh)); };
			std::vector<uint32_t> u(chunks.size() + 1), v(n);
			for (size_t i = 0; i < n; i++)
				v[i] = shifted(d, i);
			u[chunks.size()] = (uint32_t)((uint64_t)chunks.back() >> (32 - sh));
			for (size_t i = 0; i < chunks.size(); i++)
				u[i] = shifted(chunks, i);
			for (size_t j = m + 1; j-- > 0;) {
				const uint64_t top = (uint64_t)u[j + n] << 32 | u[j + n - 1];
				uint64_t qh = top / v[n - 1], rh = top % v[n - 1];
				while (qh >> 32 || qh * v[n - 2] > (rh << 32 | u[j + n - 2])) {
					qh--;
					rh += v[n - 1];
					if (rh >> 32)
						break;
				}
				uint64_t carry = 0;
				int64_t borrow = 0;
				for (size_t i = 0; i < n; i++) {
					carry += qh * v[i];
					int64_t t = (int64_t)u[i + j] - (int64_t)(uint32_t)carry + borrow;
					u[i + j] = (uint32_t)t;
					borrow = t >> 32; // 0 or -1
					carry >>= 32;
				}
				int64_t t = (int64_t)u[j + n] - (int64_t)carry + borrow;
				u[j + n] = (uint32_t)t;
				if (t < 0) { // one too large: add the divisor back
					qh--;
					uint64_t c = 0;
					for (size_t i = 0; i < n; i++) {
						c += (uint64_t)u[i + j] + v[i];
						u[i + j] = (uint32_t)c;
						c >>= 32;
					}
					u[j + n] += (uint32_t)c;
				}
				q[j] = (uint32_t)qh;
			}
			for (size_t i = 0; i < n; i++)
				r[i] = (uint32_t)(((uint64_t)u[i + 1] << 32 | u[i]) >> sh);
		}
		return {BigIntObject(std::move(q), isNegative != other.isNegative), BigIntObject(std::move(r), isNegative)};
	}

void BigIntObject::lshift(int shift) {
		if (shift == 0)
			return;
		int chunkShift = shift / 32;
		int bitShift = shift % 32;

		std::vector<uint32_t> newChunks(chunks.size() + chunkShift, 0);

		uint32_t carry = 0;
		for (size_t i = 0; i < chunks.size(); i++) {
			uint64_t val = chunks[i];
			newChunks[i + chunkShift] = (uint32_t)((val << bitShift) | carry);
			carry = (bitShift == 0) ? 0 : (uint32_t)(val >> (32 - bitShift));
		}
		if (carry)
			newChunks.push_back(carry);
		chunks = std::move(newChunks);
		trim();
	}

// & | ^ work on two's complement, so a negative operand needs its chunks inverted (+1) first; n chunks is enough for both plus a sign bit
static std::vector<uint32_t> toTwos(const BigIntObject &x, size_t n) {
	std::vector<uint32_t> w(n, 0);
	std::copy(x.chunks.begin(), x.chunks.end(), w.begin());
	if (x.isNegative) {
		uint64_t carry = 1;
		for (auto &c : w) {
			uint64_t t = (uint64_t)(uint32_t)~c + carry;
			c = (uint32_t)t;
			carry = t >> 32;
		}
	}
	return w;
}
static BigIntObject fromTwos(std::vector<uint32_t> w) {
	bool neg = !w.empty() && (w.back() & 0x80000000u);
	if (neg) {
		uint64_t carry = 1;
		for (auto &c : w) {
			uint64_t t = (uint64_t)(uint32_t)~c + carry;
			c = (uint32_t)t;
			carry = t >> 32;
		}
	}
	return BigIntObject(w, neg);
}
template <class F> static BigIntObject bitwiseOp(const BigIntObject &a, const BigIntObject &b, F f) {
	size_t n = std::max(a.chunks.size(), b.chunks.size()) + 1;
	auto x = toTwos(a, n), y = toTwos(b, n);
	for (size_t i = 0; i < n; ++i)
		x[i] = f(x[i], y[i]);
	return fromTwos(std::move(x));
}
BigIntObject BigIntObject::operator&(const BigIntObject &other) const {
	return bitwiseOp(*this, other, [](uint32_t a, uint32_t b) { return a & b; });
}
BigIntObject BigIntObject::operator|(const BigIntObject &other) const {
	return bitwiseOp(*this, other, [](uint32_t a, uint32_t b) { return a | b; });
}
BigIntObject BigIntObject::operator^(const BigIntObject &other) const {
	return bitwiseOp(*this, other, [](uint32_t a, uint32_t b) { return a ^ b; });
}

BigIntObject BigIntObject::operator<<(long long shift) const {
		if (shift < 0)
			return operator>>(-shift);
		if (shift == 0 || chunks.empty())
			return *this;
		BigIntObject result(0);
		size_t chunkShift = shift / 32;
		size_t bitShift = shift % 32;
		result.chunks.resize(chunks.size() + chunkShift + 1, 0);
		uint32_t carry = 0;
		for (size_t i = 0; i < chunks.size(); ++i) {
			result.chunks[i + chunkShift] = (chunks[i] << bitShift) | carry;
			carry = (bitShift == 0) ? 0 : (chunks[i] >> (32 - bitShift));
		}
		result.chunks[chunks.size() + chunkShift] = carry;
		result.isNegative = isNegative;
		result.trim();
		return result;
	}

BigIntObject BigIntObject::operator>>(long long shift) const {
		if (shift < 0)
			return operator<<(-shift);
		if (shift == 0 || chunks.empty())
			return *this;
		if (isNegative) { // floor shift: -((|x| - 1) >> s) - 1
			BigIntObject m = *this;
			m.isNegative = false;
			BigIntObject r = ((m - BigIntObject(1)) >> shift) + BigIntObject(1);
			r.isNegative = true;
			return r;
		}
		BigIntObject result(0);
		size_t chunkShift = shift / 32;
		size_t bitShift = shift % 32;
		if (chunkShift >= chunks.size()) {
			return BigIntObject(isNegative ? -1 : 0);
		}
		result.chunks.resize(chunks.size() - chunkShift, 0);
		uint32_t carry = isNegative ? (0xFFFFFFFF << (32 - bitShift)) : 0;
		for (long long i = chunks.size() - 1; i >= (long long)chunkShift; --i) {
			result.chunks[i - chunkShift] = (chunks[i] >> bitShift) | carry;
			carry = (bitShift == 0) ? 0 : (chunks[i] << (32 - bitShift));
		}
		result.isNegative = isNegative;
		result.trim();
		return result;
	}

Value BigIntObject::pow(Value a, Value b) {
		BigIntObject tempA(0), tempB(0);
		BigIntObject *ba = (a.type == ValueType::BIGINT)
									 ? static_cast<BigIntObject *>(a.ref.get())
									 : &(tempA = BigIntObject(a.asInt()));
		BigIntObject *bb = (b.type == ValueType::BIGINT)
									 ? static_cast<BigIntObject *>(b.ref.get())
									 : &(tempB = BigIntObject(b.asInt()));
		if (bb->isNegative)
			return Value::Int(0);
		{
			// refuse results beyond ~2M bits instead of running for hours
			bool trivial = ba->chunks.size() == 1 && ba->chunks[0] <= 1;
			if (!trivial && !(bb->chunks.size() == 1 && bb->chunks[0] == 0)) {
				unsigned long long bits = ba->chunks.size() * 32ULL - __builtin_clz(ba->chunks.back());
				if (bb->chunks.size() > 1 || (unsigned long long)bb->chunks[0] * (bits - 1) > (1ULL << 21))
					throw std::runtime_error("Integer result too large for **");
			}
		}
		BigIntObject base = *ba;
		BigIntObject exp = *bb;
		BigIntObject res(1);
		while (!exp.absLess(BigIntObject(1)) &&
				 !(exp.chunks.size() == 1 && exp.chunks[0] == 0)) {
			if (exp.chunks[0] & 1)
				res = res * base;
			uint32_t carry = 0;
			for (int i = (int)exp.chunks.size() - 1; i >= 0; i--) {
				uint32_t nextCarry = (exp.chunks[i] & 1) << 31;
				exp.chunks[i] = (exp.chunks[i] >> 1) | carry;
				carry = nextCarry;
			}
			exp.trim();
			if (exp.chunks.size() > 1 || exp.chunks[0])
				base = base * base;
		}
		return Value::BigInt(std::make_shared<BigIntObject>(res));
	}

bool ClassObject::computeMRO() {
		g_classEpoch++;
		mro.clear();
		mro.push_back(this);
		std::vector<std::vector<ClassObject *>> lists;
		for (auto &pVal : parents) {
			if (pVal.type == ValueType::CLASS) {
				auto *pClass = static_cast<ClassObject *>(pVal.ref.get());
				lists.push_back(pClass->mro);
			}
		}
		std::vector<ClassObject *> parentsList;
		for (auto &pVal : parents)
			if (pVal.type == ValueType::CLASS)
				parentsList.push_back(static_cast<ClassObject *>(pVal.ref.get()));
		if (!parentsList.empty())
			lists.push_back(parentsList);
		while (true) {
			for (size_t i = 0; i < lists.size();) {
				if (lists[i].empty())
					lists.erase(lists.begin() + i);
				else
					i++;
			}
			if (lists.empty())
				break;
			ClassObject *candidate = nullptr;
			for (size_t i = 0; i < lists.size(); i++) {
				ClassObject *head = lists[i][0];
				bool valid = true;
				for (size_t j = 0; j < lists.size(); j++) {
					for (size_t k = 1; k < lists[j].size(); k++) {
						if (lists[j][k] == head) {
							valid = false;
							break;
						}
					}
					if (!valid)
						break;
				}
				if (valid) {
					candidate = head;
					break;
				}
			}
			if (!candidate) { // the parents' orders contradict each other
				mro.assign(1, this);
				return false;
			}
			mro.push_back(candidate);
			for (size_t i = 0; i < lists.size(); i++)
				if (lists[i].front() == candidate)
					lists[i].erase(lists[i].begin());
		}
		return true;
	}

Value Value::BigInt(const std::string &str) {
	Value v;
	v.type = ValueType::BIGINT;
	std::vector<uint32_t> chunks;
	bool isNegative = false;
	size_t start = 0;
	if (!str.empty() && str[0] == '-') {
		isNegative = true;
		start = 1;
	} else if (!str.empty() && str[0] == '+') {
		start = 1;
	}

	// Parse base 10
	chunks.push_back(0);
	uint32_t group = 0, scale = 1; // nine digits at a time
	auto add = [&]() {
		uint64_t carry = group;
		for (auto &c : chunks) {
			uint64_t p = (uint64_t)c * scale + carry;
			c = (uint32_t)p;
			carry = p >> 32;
		}
		if (carry)
			chunks.push_back((uint32_t)carry);
		group = 0, scale = 1;
	};
	for (size_t i = start; i < str.length(); i++) {
		if (str[i] < '0' || str[i] > '9')
			continue;
		group = group * 10 + (uint32_t)(str[i] - '0');
		if ((scale *= 10) == 1000000000)
			add();
	}
	add();
	v.ref = std::make_shared<BigIntObject>(chunks, isNegative);
	return v;
}

Value Value::Range(double s, double e, double st, bool si, bool ei, bool f, bool locked, bool /*isConst*/) {
	bool isInvalid = false;
	if (st == 0)
		isInvalid = true;
	else if (st > 0) {
		if (s > e)
			isInvalid = true;
		else if (s == e && (!si || !ei))
			isInvalid = true;
	} else {
		if (s < e)
			isInvalid = true;
		else if (s == e && (!si || !ei))
			isInvalid = true;
	}
	if (isInvalid) {
		if (st == 0)
			st = 1; // bounds stay for printing; isValid=false makes every consumer treat it as empty
	}
	Value x;
	x.type = ValueType::RANGE;
	x.ref =
		std::make_shared<RangeObject>(s, e, st, si, ei, f, !isInvalid, locked);
	return x;
}

Value Value::Instance(Value classDef) {
	if (classDef.type != ValueType::CLASS)
		throw RuntimeError("Cannot create instance from non-class type", 0, 0);
	Value v;
	v.type = ValueType::INSTANCE;
	auto *clsPtr = static_cast<ClassObject *>(classDef.ref.get());
#ifdef VM_DEBUG_MODE
	v.__DEBUGGING__NAME__ = clsPtr->name;
#endif
	v.ref = make_shared<InstanceObject>(clsPtr);
	static_cast<InstanceObject *>(v.ref.get())->klassHold = classDef.ref;
	return v;
}

bool Value::isTruthy() const {
	if (type == ValueType::NONE || type == ValueType::NOTYPE)
		return false;
	if (type == ValueType::BOOL)
		return bVal;
	if (type == ValueType::INT)
		return iVal != 0;
	if (type == ValueType::FLOAT)
		return fVal != 0.0;
	if (type == ValueType::STRING)
		return !static_cast<StringObject *>(ref.get())->value.empty();
	if (type == ValueType::LIST)
		return !static_cast<ListObject *>(ref.get())->elements.empty();
	if (type == ValueType::BYTES)
		return !static_cast<BytesObject *>(ref.get())->data.empty();
	if (type == ValueType::SET)
		return !static_cast<SetObject *>(ref.get())->elements.empty();
	if (type == ValueType::TUPLE)
		return !static_cast<TupleObject *>(ref.get())->elements.empty();
	if (type == ValueType::DICT)
		return !static_cast<DictObject *>(ref.get())->items.empty();
	if (type == ValueType::RANGE) {
		auto *r = static_cast<RangeObject *>(ref.get());
		if (!r->isValid || r->step == 0)
			return false;
		double s = r->start;
		if (!r->startInclusive)
			s += r->step;
		if (r->step > 0)
			return (s < r->end) || (r->endInclusive && s == r->end);
		else
			return (s > r->end) || (r->endInclusive && s == r->end);
	}
	if (type == ValueType::VECTOR)
		return !static_cast<VectorObject *>(ref.get())->elements.empty();
	if (type == ValueType::BIGINT) {
		auto *b = static_cast<BigIntObject *>(ref.get());
		return b->chunks.size() > 1 || (b->chunks.size() == 1 && b->chunks[0] != 0);
	}
	if (type == ValueType::NONE || type == ValueType::NOTYPE)
		return false;
	if (type == ValueType::REFERENCE) { // as truthy as the target (a dead reference is NoType: false)
		Value *t = get_ptr_safe();
		return t && t != this && t->isTruthy();
	}
	if (type == ValueType::FIXED)
		return (fw & 0x0F) >= 9 ? fVal != 0.0 : iVal != 0;
	return true;
}

// container pairs being compared right now: meeting the same pair again (a list holding itself) counts as equal instead of recursing forever
namespace {
struct EqGuard {
	static std::set<std::pair<const void *, const void *>> &active() {
		return taskCtx().eqActive;
	}
	std::pair<const void *, const void *> key;
	bool owns = false;
	bool enter(const void *a, const void *b) {
		key = {a, b};
		return owns = active().insert(key).second;
	}
	~EqGuard() {
		if (owns)
			active().erase(key);
	}
};
} // namespace

bool Value::strictEquals(const Value &other) const {
	// two different containers that contain themselves would recurse until the native stack is gone
	int &eqDepth = g_hot.eqDepth;
	struct EqDepth {
		bool on;
		EqDepth(int &d, bool o) : on(o) {
			if (on)
				d++;
			if (on && d > MAX_NEST_DEPTH) {
				d--;
				on = false;
				throw RecursionError("Maximum nesting depth exceeded (1000 nested containers). Does a container hold itself, or is the nesting far too deep?", 0, 0);
			}
		}
		~EqDepth() {
			if (on)
				g_hot.eqDepth--;
		}
	} eqGuard(eqDepth, type > ValueType::BOOL && type != ValueType::BIGINT && type != ValueType::FIXED);
	if (type == ValueType::REFERENCE || other.type == ValueType::REFERENCE) { // compare targets; a dead reference is NoType
		Value na = Value::NoType();
		Value a = type == ValueType::REFERENCE ? (get_ptr_safe() && get_ptr_safe() != this ? *get_ptr_safe() : na) : *this;
		Value b = other.type == ValueType::REFERENCE ? (other.get_ptr_safe() && other.get_ptr_safe() != &other ? *other.get_ptr_safe() : na) : other;
		return a.strictEquals(b);
	}
	if (type != other.type) {
		if (type == ValueType::BIGINT && other.type == ValueType::INT) { // by numeric value (2026-12-19)
			long long v;
			return static_cast<BigIntObject *>(ref.get())->fitsInt64(v) && v == other.iVal;
		}
		if (type == ValueType::INT && other.type == ValueType::BIGINT) {
			long long v;
			return static_cast<BigIntObject *>(other.ref.get())->fitsInt64(v) && v == iVal;
		}
		return false;
	}
	if (ref && ref == other.ref && (type == ValueType::LIST || type == ValueType::BYTES || type == ValueType::SET || type == ValueType::DICT || type == ValueType::TUPLE || type == ValueType::VECTOR)) // one container is equal to itself (also when it contains itself)
		return true;
	EqGuard guard;
	if ((type == ValueType::LIST || type == ValueType::TUPLE || type == ValueType::DICT || type == ValueType::INSTANCE) && !guard.enter(ref.get(), other.ref.get()))
		return true;
	switch (type) {
	case ValueType::INT:
		return iVal == other.iVal;
	case ValueType::FLOAT:
		return fVal == other.fVal;
	case ValueType::FIXED: // === needs the same kind: uint8(1) === int16(1) is false, as 1 === 1.0 is
		return (fw & 0x0F) == (other.fw & 0x0F) && ((fw & 0x0F) >= 9 ? fVal == other.fVal : iVal == other.iVal);
	case ValueType::BOOL:
		return bVal == other.bVal;
	case ValueType::STRING:
		return asString() == other.asString();
	case ValueType::NONE:
	case ValueType::NOTYPE:
		return true;
	case ValueType::BIGINT: {
		return *static_cast<BigIntObject *>(ref.get()) ==
				 *static_cast<BigIntObject *>(other.ref.get());
	}
	case ValueType::LIST: {
		auto *l1 = static_cast<ListObject *>(ref.get());
		auto *l2 = static_cast<ListObject *>(other.ref.get());
		if (l1->elements.size() != l2->elements.size())
			return false;
		for (size_t i = 0; i < l1->elements.size(); ++i)
			if (!l1->elements[i].strictEquals(l2->elements[i]))
				return false;
		return true;
	}
	case ValueType::BYTES:
		return static_cast<BytesObject *>(ref.get())->data == static_cast<BytesObject *>(other.ref.get())->data;
	case ValueType::SET: {
		auto *s1 = static_cast<SetObject *>(ref.get());
		auto *s2 = static_cast<SetObject *>(other.ref.get());
		if (s1->elements.size() != s2->elements.size())
			return false;
		for (const auto &v1 : s1->elements)
			if (setFind(s2->elements, v1) == s2->elements.end())
				return false;
		return true;
	}
	case ValueType::RANGE: {
		auto *r1 = static_cast<RangeObject *>(ref.get());
		auto *r2 = static_cast<RangeObject *>(other.ref.get());
		return r1->start == r2->start && r1->end == r2->end &&
				 r1->step == r2->step &&
				 r1->startInclusive == r2->startInclusive &&
				 r1->endInclusive == r2->endInclusive;
	}
	case ValueType::TUPLE: {
		auto *t1 = static_cast<TupleObject *>(ref.get());
		auto *t2 = static_cast<TupleObject *>(other.ref.get());
		if (t1->elements.size() != t2->elements.size())
			return false;
		for (size_t i = 0; i < t1->elements.size(); ++i)
			if (!t1->elements[i].strictEquals(t2->elements[i]))
				return false;
		return true;
	}
	case ValueType::DICT: {
		auto *d1 = static_cast<DictObject *>(ref.get());
		auto *d2 = static_cast<DictObject *>(other.ref.get());
		if (d1->items.size() != d2->items.size())
			return false;
		for (const auto &[k, v] : d1->items) {
			if (d2->items.find(k) == d2->items.end())
				return false;
			if (!v.strictEquals(d2->items.at(k)))
				return false;
		}
		return true;
	}
	case ValueType::PAIRED:
		return false;
	case ValueType::FUNCTION:
	case ValueType::NATIVE_FUNCTION:
	case ValueType::OVERLOAD:
	case ValueType::CLASS:
		return ref.get() == other.ref.get(); // callables are equal only when they are the same object
	case ValueType::VECTOR: {
		auto *v1 = static_cast<VectorObject *>(ref.get());
		auto *v2 = static_cast<VectorObject *>(other.ref.get());
		if (v1->elements.size() != v2->elements.size())
			return false;
		for (size_t i = 0; i < v1->elements.size(); i++) {
			if (std::abs(v1->elements[i].asFloat() - v2->elements[i].asFloat()) >
				 1e-9)
				return false;
		}
		return true;
	}
	case ValueType::INSTANCE: {
		auto *inst1 = static_cast<InstanceObject *>(ref.get());
		auto *inst2 = static_cast<InstanceObject *>(other.ref.get());
		if (inst1 == inst2)
			return true;
		if (inst1->klass->name != inst2->klass->name)
			return false;
		if (inst1->fields.size() != inst2->fields.size())
			return false;
		for (const auto &[k, v] : inst1->fields) {
			if (inst2->fields.find(k) == inst2->fields.end() || !v.strictEquals(inst2->fields.at(k)))
				return false;
		}
		return true;
	}
	default:
		return false;
	}
	return false;
}

void DictObject::refreshModule(const Value &key) {
	if (!isModule || key.type != ValueType::STRING)
		return;
	auto env = moduleEnv.lock();
	auto it = items.find(key);
	if (!env || it == items.end() || !env->vars.count(key.asString()))
		return;
	const Var &var = env->vars.at(key.asString());
	if (!var.isConst && !var.alias && var.value.type != ValueType::REFERENCE)
		it->second = var.value;
}

void DictObject::refreshModuleAll() {
	if (isModule)
		for (auto &kv : items)
			refreshModule(kv.first);
}

std::size_t ValueHash::operator()(const Value &v) const {
	// scalars and strings cannot nest: skip the depth guard (same hash values as the general path below)
	if (v.type == ValueType::INT)
		return std::hash<long long>{}(v.iVal) + 0x9e3779b9;
	if (v.type == ValueType::STRING && v.ref)
		return std::hash<string>{}(static_cast<StringObject *>(v.ref.get())->value) + 0x9e3779b9;
	// containers hash their contents; past this depth (an object that holds itself) stop descending: equal values still hash alike
	int &depth = g_hot.hashDepth;
	struct DepthGuard {
		DepthGuard() { ++g_hot.hashDepth; }
		~DepthGuard() { --g_hot.hashDepth; }
	} depthGuard;
	if (depth > 32)
		return 0;
	size_t seed = 0;
	auto hash_combine = [&](size_t hash) {
		seed ^= hash + 0x9e3779b9 + (seed << 6) + (seed >> 2);
	};
	switch (v.type) {
	case ValueType::INT:
		hash_combine(std::hash<long long>{}(v.asInt()));
		break;
	case ValueType::FLOAT:
		hash_combine(std::hash<double>{}(v.asFloat()));
		break;
	case ValueType::BIGINT: { // a value that fits 64 bits hashes as that int (it is `===` to it); a big one by its limbs
		auto *b = static_cast<BigIntObject *>(v.ref.get());
		long long small;
		if (b->fitsInt64(small))
			hash_combine(std::hash<long long>{}(small));
		else {
			hash_combine(b->isNegative);
			for (uint32_t c : b->chunks)
				hash_combine(c);
		}
		break;
	}
	case ValueType::FIXED:
		hash_combine((fwKind(v) >= FW_F32 ? std::hash<double>{}(v.fVal) : std::hash<long long>{}(v.iVal)) + fwKind(v));
		break;
	case ValueType::BOOL:
		hash_combine(std::hash<bool>{}(v.asBool()));
		break;
	case ValueType::STRING:
		hash_combine(std::hash<string>{}(v.asString()));
		break;
	case ValueType::NONE:
		hash_combine(0);
		break;
	case ValueType::INSTANCE: {
		auto *inst = static_cast<InstanceObject *>(v.ref.get());
		hash_combine(std::hash<string>{}(inst->klass->name));
		// an object met inside another object hashes by its class only: objects that point at each other (a grid of cells)
		// would otherwise be walked along every path (exponential). Equal objects still hash alike.
		int &instDepth = g_hot.hashInstDepth;
		if (instDepth > 0)
			break;
		struct InstDepth {
			InstDepth() { ++g_hot.hashInstDepth; }
			~InstDepth() { --g_hot.hashInstDepth; }
		} instGuard;
		size_t fieldsXor = 0;
		for (const auto &[key, val] : inst->fields) {
			size_t pairHash = std::hash<string>{}(key);
			size_t valHash = ValueHash{}(val);
			pairHash ^=
				valHash + 0x9e3779b9 + (pairHash << 6) + (pairHash >> 2);
			fieldsXor ^= pairHash;
		}
		hash_combine(fieldsXor);
		break;
	}
	case ValueType::TUPLE: {
		auto *t = static_cast<TupleObject *>(v.ref.get());
		for (const auto &elem : t->elements)
			hash_combine(ValueHash{}(elem));
		break;
	}
	case ValueType::LIST: {
		auto *l = static_cast<ListObject *>(v.ref.get());
		for (const auto &elem : l->elements)
			hash_combine(ValueHash{}(elem));
		break;
	}
	case ValueType::BYTES:
		for (uint8_t b : static_cast<BytesObject *>(v.ref.get())->data)
			hash_combine(b);
		break;
	case ValueType::SET: {
		auto *s = static_cast<SetObject *>(v.ref.get());
		size_t xorSum = 0;
		for (const auto &elem : s->elements)
			xorSum ^= ValueHash{}(elem);
		hash_combine(xorSum);
		break;
	}
	case ValueType::VECTOR: {
		auto *vec = static_cast<VectorObject *>(v.ref.get());
		hash_combine(vec->elements.size());
		for (auto &elem : vec->elements) {
			hash_combine(ValueHash{}(elem));
		}
		break;
	}
	default:
		hash_combine(std::hash<int>{}((int)v.type));
	}
	return seed;
}

Value defaultOf(ValueType t) {
	switch (t) {
	case ValueType::INT:
		return Value::Int(0);
	case ValueType::FLOAT:
		return Value::Float(0.0);
	case ValueType::BOOL:
		return Value::Bool(false);
	case ValueType::STRING:
		return Value::String("");
	case ValueType::NONE:
		return Value::None();
	case ValueType::NOTYPE:
		return Value::NoType();
	case ValueType::LIST:
		return Value::List({});
	case ValueType::DICT:
		return Value::Dict({});
	case ValueType::SET:
		return Value::Set({});
	case ValueType::TUPLE:
		return Value::Tuple({});
	default:
		return Value::NoType();
	}
}

void Env::set(const string &n, Value v, bool locked, bool isConstVar) {
#ifdef VM_DEBUG_MODE
		v.__DEBUGGING__NAME__ = n;
#endif
		auto it = vars.find(n);
		if (it != vars.end()) {
			Var &existing = it->second;
			if (v.type == ValueType::REFERENCE && v.get_ptr_safe()) {
				// a reference object (`@xs[i]`, a field, a dict entry) is kept: it knows when its target dies or moves, a raw pointer would dangle
				existing.alias = v.ref && v.ref->type == ValueType::REFERENCE ? nullptr : v.get_ptr_safe();
				existing.value = std::move(v);
				existing.isLocked = locked;
				existing.isConst = isConstVar;
				return;
			}
			if (existing.alias) {
				if (existing.isConst) {
					throw RuntimeError("Cannot reassign a constant variable '" + n + "'", 0, 0);
				}
				if (existing.isLocked && existing.alias->type != v.type) {
					throw RuntimeError("Type mismatch: variable '" + n + "' is type-locked.", 0, 0);
				}
				bool wasConst = existing.alias->isConst;
				bool wasLocked = existing.alias->isLocked;
				*existing.alias = std::move(v);
				existing.alias->isConst = wasConst;
				existing.alias->isLocked = wasLocked;
				return;
			}
			if (existing.isLocked && existing.value.type != v.type) {
				throw RuntimeError(
					"Type mismatch: variable '" + n + "' is type-locked.", 0, 0);
			}

			if (existing.isConst) {
				if (existing.value.type == v.type && existing.value.ref == v.ref && (v.ref || existing.value.strictEquals(v))) {
					return; // Already set to the exact same constant reference, safely skip!
				}
				throw RuntimeError("Cannot reassign a constant variable '" + n + "'", 0, 0);
			}

			existing.value = v;
			v.isLocked = existing.isLocked;
			v.isConst = existing.isConst;
			return;
		}
		v.isLocked = locked;
		v.isConst = isConstVar;
		if (locked && v.ref)
			v.ref->typeLocked = true;
		Value *target = (v.type == ValueType::REFERENCE && v.get_ptr_safe() && !(v.ref && v.ref->type == ValueType::REFERENCE)) ? v.get_ptr_safe() : nullptr;
		vars[n] = Var{v, target, isConstVar, locked, 0, (unsigned)vars.size() + 1};
	}

void Env::declare(const string &n, Value v, bool locked, bool isConstVar) {
		auto it = vars.find(n);
		if (it == vars.end())
			return set(n, std::move(v), locked, isConstVar);
		Var &old = it->second; // stays at its address: the VM's global cache points at it
		old.alias = nullptr;
		old.isConst = old.isLocked = false;
		if (locked && v.ref)
			v.ref->typeLocked = true;
		set(n, std::move(v), locked, isConstVar);
		old.isConst = old.value.isConst = isConstVar;
		old.isLocked = old.value.isLocked = locked;
	}

Value Env::get(const string &n) {
		Var &var = lookup(n);
		Value val;
		if (var.alias) {
			val = *var.alias;
		} else if (var.value.type == ValueType::REFERENCE && var.value.get_ptr_safe()) {
			val = *var.value.get_ptr_safe();
		} else {
			val = var.value;
		}
		val.isConst = var.isConst;
		val.isLocked = var.isLocked;
		return val;
	}

void Env::assign(const string &n, Value v) {
		Var &var = lookup(n);

		if (var.isConst) {
			throw RuntimeError("Cannot reassign a constant variable '" + n + "'", 0, 0);
		}

		Value *target = var.alias ? var.alias : ((var.value.type == ValueType::REFERENCE) ? var.value.get_ptr_safe() : nullptr);
		if (target) {
			if (target->isConst) {
				throw RuntimeError("Cannot assign to const variable via reference '" + n + "'", 0, 0);
			}
			if (var.isLocked && target->type != v.type) {
				throw RuntimeError("Type mismatch: variable '" + n + "' is type-locked.", 0, 0);
			}
			bool wasConst = target->isConst;
			bool wasLocked = target->isLocked;
			*target = std::move(v);
			target->isConst = wasConst;
			target->isLocked = wasLocked;
			return;
		}

		if (var.isLocked && var.value.type != v.type) {
			throw RuntimeError("Type mismatch: variable '" + n + "' is type-locked.", 0, 0);
		}

		bool wasConst = var.value.isConst;
		bool wasLocked = var.value.isLocked;
		var.value = std::move(v);
		var.value.isConst = wasConst;
		var.value.isLocked = wasLocked;
	}

std::string bigIntToString(BigIntObject *big) {
	std::vector<uint32_t> rest = big->chunks, parts; // nine digits each, the last ones first
	while (rest.size() > 1 || (!rest.empty() && rest[0]))
		parts.push_back(divMod1e9(rest));
	if (parts.empty())
		return "0";
	std::string out = (big->isNegative ? "-" : "") + std::to_string(parts.back());
	for (size_t i = parts.size() - 1; i-- > 0;) {
		const std::string p = std::to_string(parts[i]);
		out.append(9 - p.size(), '0') += p;
	}
	return out;
}

// element text inside a container: strings are quoted, exactly like print shows them
static std::string nestedToString(const Value &v, int line, int col) {
	if (v.type == ValueType::STRING)
		return "\"" + v.asString() + "\"";
	return valueToString(v, line, col);
}

std::string valueToString(const Value &shown, int line, int col) {
	if (shown.type == ValueType::INT) // the common text needs no guards
		return std::to_string(shown.iVal);
	if (shown.type == ValueType::STRING)
		return shown.asString();
	NestGuard nestGuard;
	const Value v = shown; // a copy keeps the object alive while user __to_string__ code runs (it may empty the container that holds `shown`)
	// a container that contains itself prints "<self>" (as println does) instead of recursing forever
	auto &active = taskCtx().toStringActive;
	const HeapObject *activeKey = nullptr;
	if (v.ref && (v.type == ValueType::LIST || v.type == ValueType::SET || v.type == ValueType::DICT || v.type == ValueType::VECTOR || v.type == ValueType::TUPLE)) {
		if (!active.insert(v.ref.get()).second)
			return "<self>";
		activeKey = v.ref.get();
	}
	struct Release {
		std::unordered_set<const HeapObject *> &s;
		const HeapObject *k;
		~Release() { if (k) s.erase(k); }
	} release{active, activeKey};
	switch (v.type) {
	case ValueType::BOOL:
		return v.asBool() ? "true" : "false";
	case ValueType::NONE:
		return "None";
	case ValueType::NOTYPE:
		return "NoType";
	case ValueType::FLOAT:
		return formatNumber(v.asFloat());
	case ValueType::FIXED:
		return fixedToString(v);
	case ValueType::INT:
		return std::to_string(v.asInt());
	case ValueType::STRING:
		return v.asString();
	case ValueType::FUNCTION: { // same text as print gives
		const string &fname = static_cast<FunctionObject *>(v.ref.get())->name;
		return "<function" + (fname.empty() ? "" : " " + fname) + ">";
	}
	case ValueType::NATIVE_FUNCTION: { // same text as print gives
		auto &held = static_cast<NativeFunctionObject *>(v.ref.get())->held;
		if (!static_cast<NativeFunctionObject *>(v.ref.get())->name.empty())
			return "<function " + static_cast<NativeFunctionObject *>(v.ref.get())->name + ">";
		if (held.size() == 2 && held[0].type == ValueType::INSTANCE && held[1].type == ValueType::FUNCTION)
			return "<bound method " + static_cast<InstanceObject *>(held[0].ref.get())->klass->name + "." + static_cast<FunctionObject *>(held[1].ref.get())->name + ">";
		return "<native function>";
	}
	case ValueType::CLASS:
		return static_cast<ClassObject *>(v.ref.get())->toString();
	case ValueType::INSTANCE:
		return instanceText(v);
	case ValueType::ERROR: {
		auto *err = static_cast<ErrorObject *>(v.ref.get());
		return "<Error: " + err->errType + ": " + err->message + ">";
	}
	case ValueType::SET: {
		auto *s = static_cast<SetObject *>(v.ref.get());
		if (s->elements.empty())
			return "{,}";
		string str = "{";
		std::vector<Value> snap(s->elements.begin(), s->elements.end()); // user __to_string__ may change the set
		for (size_t i = 0; i < snap.size(); i++) {
			str += nestedToString(snap[i], line, col);
			if (i + 1 < snap.size())
				str += ", ";
		}
		str += '}';
		return str;
	}
	case ValueType::BYTES:
		return bytesRepr(static_cast<BytesObject *>(v.ref.get())->data);
	case ValueType::LIST: {
		auto *s = static_cast<ListObject *>(v.ref.get());
		string str = "[";
		for (size_t i = 0; i < s->elements.size(); i++) {
			str += nestedToString(s->elements[i], line, col);
			if (i + 1 < s->elements.size())
				str += ", ";
		}
		str += ']';
		return str;
	}
	case ValueType::RANGE: {
		auto *r = static_cast<RangeObject *>(v.ref.get());
		string s;
		auto fmt = [&](double d) {
			return r->isFloat ? formatNumber(d) : std::to_string((long long)d);
		};
		s += (r->startInclusive ? "[" : "(") + fmt(r->start) + ".." + fmt(r->end);
		if (r->step != 1)
			s += ".." + fmt(r->step);
		s += r->endInclusive ? "]" : ")";
		return s;
	}
	case ValueType::TUPLE: {
		auto *list = static_cast<TupleObject *>(v.ref.get());
		if (list->elements.empty())
			return "()";
		string str = "(";
		for (size_t i = 0; i < list->elements.size(); i++) {
			str += nestedToString(list->elements[i], line, col);
			if (i + 1 < list->elements.size())
				str += ", ";
			else if (list->elements.size() == 1)
				str += ',';
		}
		str += ')';
		return str;
	}
	case ValueType::DICT: {
		auto *d = static_cast<DictObject *>(v.ref.get());
		d->refreshModuleAll();
		if (d->items.empty())
			return "{:}";
		string s = "{";
		std::vector<std::pair<Value, Value>> snap(d->items.begin(), d->items.end()); // user __to_string__ may change the dict
		for (size_t count = 0; count < snap.size(); count++) {
			s += nestedToString(snap[count].first, line, col) + " : " +
				  nestedToString(snap[count].second, line, col);
			if (count + 1 < snap.size())
				s += ", ";
		}
		s += '}';
		return s;
	}
	case ValueType::VECTOR: {
		auto *vec = static_cast<VectorObject *>(v.ref.get());
		string s = "<";
		for (size_t i = 0; i < vec->elements.size(); i++) {
			s += valueToString(vec->elements[i]);
			if (i < vec->elements.size() - 1)
				s += ", ";
		}
		s += '>';
		return s;
	}
	case ValueType::BIGINT: {
		auto *big = static_cast<BigIntObject *>(v.ref.get());
		return bigIntToString(big);
	}
	case ValueType::REFERENCE: {
		return valueToString(*(v.get_ptr_safe()));
	}
	case ValueType::SUPER: {
		return "<super>";
	}
	case ValueType::PAIRED: {
		return "<Paired Object>";
	}
	case ValueType::OMIT_MARKER: {
		return "Omit_marker";
	}
	case ValueType::FILE: {
		auto *file = static_cast<FileObject *>(v.ref.get());
		return "<File: at path: " + file->path;
	}
	default:
		throw TypeError("Cannot implicitly convert this type to string " +
								 to_string((int)v.type),
			line, col);
	}
}

std::string PrintStackForDebug(const std::vector<Value> &stack) {
	std::string result = "start -> [";
	for (auto val = stack.begin(); val < stack.end(); val++) {
		result += PrintProperty(*val);
		switch (val->type) {
		case ValueType::NOTYPE:
			result += "NoType";
			break;
		case ValueType::NONE:
			result += "None";
			break;
		case ValueType::INT:
			result += "Int";
			break;
		case ValueType::FLOAT:
			result += "Float";
			break;
		case ValueType::STRING:
			result += "String";
			break;
		case ValueType::BOOL:
			result += "Bool";
			break;
		case ValueType::BYTES:
			result += "Bytes";
			break;
		case ValueType::LIST:
			result += "List";
			break;
		case ValueType::VECTOR:
			result += "Vector";
			break;
		case ValueType::DICT:
			result += "Dict";
			break;
		case ValueType::SLICE:
			result += "Slice";
			break;
		case ValueType::BIGINT:
			result += "BigInt";
			break;
		case ValueType::PAIRED:
			result += "Paired";
			break;
		case ValueType::RANGE:
			result += "Range";
			break;
		case ValueType::TUPLE:
			result += "Tuple";
			break;
		case ValueType::SET:
			result += "Set";
			break;
		case ValueType::FUNCTION:
			result += "Func";
			break;
		case ValueType::NATIVE_FUNCTION:
			result += "NFunc";
			break;
		case ValueType::FILE:
			result += "File";
			break;
		case ValueType::OVERLOAD:
			result += "Overload";
			break;
		case ValueType::OMIT_MARKER:
			result += "OmitMarker";
			break;
		case ValueType::REFERENCE:
			result += "Refrance";
			break;
		case ValueType::ERROR:
			result += "Error";
			break;
		case ValueType::CLASS:
			result += "Class";
			break;
		case ValueType::INSTANCE:
			result += "Instance";
			break;
		case ValueType::SUPER:
			result += "Super";
			break;
		default:
			result += "Unknown";
			break;
		}
		if (DEBUGGER_MODE_IS_ENABLED) {
			result += ' ';
#ifdef VM_DEBUG_MODE
			result += val->__DEBUGGING__NAME__;
#endif
			result += (" " + valueToString(*val));
		}
		if (val != stack.end() - 1)
			result += ", ";
	}
	return result + "] <- end";
}

std::string magic_methods_to_string(Magic_Methods Magic_method) {
	// in the order of the Magic_Methods enum: the name the VM looks a method up by is the enumerator's own name
	static const char *const names[] = {
		"__construct__",
		"__destruct__",
		"__copy__",
		"__clone__",
		"__ref__",
		"__mro__",
		"__display__",
		"__inspect__",
		"__plus__",
		"__r_plus__",
		"__minus__",
		"__r_minus__",
		"__times__",
		"__r_times__",
		"__divide__",
		"__r_divide__",
		"__int_divide__",
		"__r_int_divide__",
		"__power__",
		"__r_power__",
		"__modulo__",
		"__r_modulo__",
		"__plus_eq__",
		"__minus_eq__",
		"__times_eq__",
		"__divide_eq__",
		"__int_divide_eq__",
		"__power_eq__",
		"__modulo_eq__",
		"__negative__",
		"__increment__",
		"__decrement__",
		"__invert__",
		"__xor__",
		"__r_xor__",
		"__nand__",
		"__r_nand__",
		"__nor__",
		"__r_nor__",
		"__nxor__",
		"__r_nxor__",
		"__bit_and__",
		"__r_bit_and__",
		"__bit_or__",
		"__r_bit_or__",
		"__bit_xor__",
		"__r_bit_xor__",
		"__bit_shl__",
		"__r_bit_shl__",
		"__bit_shr__",
		"__r_bit_shr__",
		"__equals__",
		"__differs__",
		"__identical__",
		"__distinct__",
		"__less__",
		"__less_eq__",
		"__greater__",
		"__greater_eq__",
		"__count__",
		"__at__",
		"__put__",
		"__call__",
		"__has__",
		"__lacks__",
		"__traverse__",
		"__advance__",
		"__to_int__",
		"__to_float__",
		"__to_string__",
		"__to_bool__",
		"__to_list__",
		"__to_set__",
		"__to_dict__",
		"__to_tuple__",
		"__to_vector__",
		"__to_range__",
		"__var_count__",
		"__var_names__",
		"__var_values__",
		"__var_pairs__",
		"__var_reverse_pairs__",
		"__function_count__",
		"__function_names__",
		"__all_count__",
		"__all_names__",
	};
	size_t i = (size_t)Magic_method;
	return i < sizeof(names) / sizeof(names[0]) ? names[i] : "_";
}

std::string OpCodeToString(OpCode num) {
	switch (num) {
	case OpCode::OP_CONSTANT:
		return "OP_CONSTANT";
	case OpCode::OP_CONSTANT_LONG:
		return "OP_CONSTANT_LONG";
	case OpCode::OP_TRUE:
		return "OP_TRUE";
	case OpCode::OP_FALSE:
		return "OP_FALSE";
	case OpCode::OP_NONE:
		return "OP_NONE";
	case OpCode::OP_NOTYPE:
		return "OP_NOTYPE";
	case OpCode::OP_DEFINE_VAR:
		return "OP_DEFINE_VAR";
	case OpCode::OP_GET_VAR:
		return "OP_GET_VAR";
	case OpCode::OP_SET_VAR:
		return "OP_SET_VAR";
	case OpCode::OP_DEEP_COPY:
		return "OP_DEEP_COPY";
	case OpCode::OP_REF_LOCAL:
		return "OP_REF_LOCAL";
	case OpCode::OP_DEFINE_REF:
		return "OP_DEFINE_REF";
	case OpCode::OP_REF_VAR:
		return "OP_REF_VAR";
	case OpCode::OP_REF_INDEX:
		return "OP_REF_INDEX";
	case OpCode::OP_SET_REF:
		return "OP_SET_REF";
	case OpCode::OP_SHALLOW_COPY:
		return "OP_SHALLOW_COPY";
	case OpCode::OP_MULTI_SET:
		return "OP_MULTI_LET";
	case OpCode::OP_GET_LOCAL:
		return "OP_GET_LOCAL";
	case OpCode::OP_SET_LOCAL:
		return "OP_SET_LOCAL";
	case OpCode::OP_INC_LOCAL:
		return "OP_INC_LOCAL";
	case OpCode::OP_SET_FLAGS:
		return "OP_SET_FLAGS";
	case OpCode::OP_REF_PROPERTY:
		return "OP_REF_PROPERTY";
	case OpCode::OP_DELETE:
		return "OP_DELETE";
	case OpCode::OP_ADD:
		return "OP_ADD";
	case OpCode::OP_FAST_IADD:
		return "OP_FAST_IADD";
	case OpCode::OP_FAST_ISUB:
		return "OP_FAST_ISUB";
	case OpCode::OP_FAST_IMUL:
		return "OP_FAST_IMUL";
	case OpCode::OP_FAST_IDIV:
		return "OP_FAST_IDIV";
	case OpCode::OP_FAST_FADD:
		return "OP_FAST_FADD";
	case OpCode::OP_FAST_FSUB:
		return "OP_FAST_FSUB";
	case OpCode::OP_FAST_FMUL:
		return "OP_FAST_FMUL";
	case OpCode::OP_FAST_FDIV:
		return "OP_FAST_FDIV";
	case OpCode::OP_FAST_SADD:
		return "OP_FAST_SADD";
	case OpCode::OP_CTLE_TICK:
		return "OP_CTLE_TICK";
	case OpCode::OP_SUB:
		return "OP_SUB";
	case OpCode::OP_MUL:
		return "OP_MUL";
	case OpCode::OP_DIV:
		return "OP_DIV";
	case OpCode::OP_FLOOR_DIV:
		return "OP_FLOOR_DIV";
	case OpCode::OP_MOD:
		return "OP_MOD";
	case OpCode::OP_POW:
		return "OP_POW";
	case OpCode::OP_IADD:
		return "OP_IADD";
	case OpCode::OP_ISUB:
		return "OP_ISUB";
	case OpCode::OP_IMUL:
		return "OP_IMUL";
	case OpCode::OP_IDIV:
		return "OP_IDIV";
	case OpCode::OP_IFLOOR_DIV:
		return "OP_IFLOOR_DIV";
	case OpCode::OP_IMOD:
		return "OP_IMOD";
	case OpCode::OP_IPOW:
		return "OP_IPOW";
	case OpCode::OP_DUP:
		return "OP_DUP";
	case OpCode::OP_DUP_2:
		return "OP_DUP_2";
	case OpCode::OP_EQ:
		return "OP_EQ";
	case OpCode::OP_NEQ:
		return "OP_NEQ";
	case OpCode::OP_LT:
		return "OP_LT";
	case OpCode::OP_GT:
		return "OP_GT";
	case OpCode::OP_LTE:
		return "OP_LTE";
	case OpCode::OP_GTE:
		return "OP_GTE";
	case OpCode::OP_COLON:
		return "OP_COLON";
	case OpCode::OP_STRICT_NEQ:
		return "OP_STRICT_NEQ";
	case OpCode::OP_NOT:
		return "OP_NOT";
	case OpCode::OP_AND:
		return "OP_AND";
	case OpCode::OP_OR:
		return "OP_OR";
	case OpCode::OP_XOR:
		return "OP_XOR";
	case OpCode::OP_IS:
		return "OP_IS";
	case OpCode::OP_IN:
		return "OP_IN";
	case OpCode::OP_IS_NOT:
		return "OP_IS_NOT";
	case OpCode::OP_STRICT_EQ:
		return "OP_STRICT_EQ";
	case OpCode::OP_IS_IN:
		return "OP_IS_IN";
	case OpCode::OP_IS_NOT_IN:
		return "OP_IS_NOT_IN";
	case OpCode::OP_NXOR:
		return "OP_NXOR";
	case OpCode::OP_NAND:
		return "OP_NAND";
	case OpCode::OP_NOR:
		return "OP_NOR";
	case OpCode::OP_NEGATE:
		return "OP_NEGATE";
	case OpCode::OP_SHIELD_END:
		return "OP_SHIELD_END";
	case OpCode::OP_DECREMENT:
		return "OP_DECREMENT";
	case OpCode::OP_BITWISE_AND:
		return "OP_BITWISE_AND";
	case OpCode::OP_BITWISE_OR:
		return "OP_BITWISE_OR";
	case OpCode::OP_BITWISE_XOR:
		return "OP_BITWISE_XOR";
	case OpCode::OP_BITWISE_NOT:
		return "OP_BITWISE_NOT";
	case OpCode::OP_BITWISE_SHL:
		return "OP_BITWISE_SHL";
	case OpCode::OP_BITWISE_SHR:
		return "OP_BITWISE_SHR";
	case OpCode::OP_PRE_INCREMENT:
		return "OP_PRE_INCREMENT";
	case OpCode::OP_PRE_DECREMENT:
		return "OP_PRE_DECREMENT";
	case OpCode::OP_BUILD_LIST:
		return "OP_BUILD_LIST";
	case OpCode::OP_BUILD_TUPLE:
		return "OP_BUILD_TUPLE";
	case OpCode::OP_BUILD_SET:
		return "OP_BUILD_SET";
	case OpCode::OP_BUILD_DICT:
		return "OP_BUILD_DICT";
	case OpCode::OP_UNPACK_DICT:
		return "OP_UNPACK_DICT";
	case OpCode::OP_BUILD_RANGE:
		return "OP_BUILD_RANGE";
	case OpCode::OP_BUILD_VECTOR:
		return "OP_BUILD_VECTOR";
	case OpCode::OP_BUILD_FSTRING:
		return "OP_BUILD_FSTRING";
	case OpCode::OP_BUILD_FILE:
		return "OP_BUILD_FILE";
	case OpCode::OP_BUILD_SLICE:
		return "OP_BUILD_SLICE";
	case OpCode::OP_CLASS:
		return "OP_CLASS";
	case OpCode::OP_METHOD:
		return "OP_METHOD";
	case OpCode::OP_GET_PROPERTY:
		return "OP_GET_PROPERTY";
	case OpCode::OP_SET_PROPERTY:
		return "OP_SET_PROPERTY";
	case OpCode::OP_INC_PROPERTY:
		return "OP_INC_PROPERTY";
	case OpCode::OP_CLASS_FIELD:
		return "OP_CLASS_FIELD";
	case OpCode::OP_SUPER:
		return "OP_SUPER";
	case OpCode::OP_LIST_APPEND:
		return "OP_LIST_APPEND";
	case OpCode::OP_SET_ADD:
		return "OP_SET_ADD";
	case OpCode::OP_DICT_SET:
		return "OP_DICT_SET";
	case OpCode::OP_LIST_TO_TUPLE:
		return "OP_LIST_TO_TUPLE";
	case OpCode::OP_LIST_TO_VECTOR:
		return "OP_LIST_TO_VECTOR";
	case OpCode::OP_GET_INDEX:
		return "OP_GET_INDEX";
	case OpCode::OP_SET_INDEX:
		return "OP_SET_INDEX";
	case OpCode::OP_INC_INDEX:
		return "OP_INC_INDEX";
	case OpCode::OP_INVOKE:
		return "OP_INVOKE";
	case OpCode::OP_CALL:
		return "OP_CALL";
	case OpCode::OP_JUMP:
		return "OP_JUMP";
	case OpCode::OP_JUMP_IF_FALSE:
		return "OP_JUMP_IF_FALSE";
	case OpCode::OP_LOOP:
		return "OP_LOOP";
	case OpCode::OP_RETURN:
		return "OP_RETURN";
	case OpCode::OP_TO_STREAM:
		return "OP_TO_STREAM";
	case OpCode::OP_JUMP_IF_NOT_LT:
		return "OP_JUMP_IF_NOT_LT";
	case OpCode::OP_BREAK:
		return "OP_BREAK";
	case OpCode::OP_CONTINUE:
		return "OP_CONTINUE";
	case OpCode::OP_SKIP:
		return "OP_SKIP";
	case OpCode::OP_SHIELD_BEGIN:
		return "OP_SHIELD_BEGIN";
	case OpCode::OP_FOR_ITER:
		return "OP_FOR_ITER";
	case OpCode::OP_SKIP_ITER:
		return "OP_SKIP_ITER";
	case OpCode::OP_SWITCH_TABLE:
		return "OP_SWITCH_TABLE";
	case OpCode::OP_THROW:
		return "OP_THROW";
	case OpCode::OP_POP_CHECK:
		return "OP_POP_CHECK";
	case OpCode::OP_IMPORT:
		return "OP_IMPORT";
	case OpCode::OP_POP:
		return "OP_POP";
	case OpCode::OP_DEBUG_NAME:
		return "OP_DEBUG_NAME";
	case OpCode::OP_REPL_PRINT:
		return "OP_REPL_PRINT";
	case OpCode::OP_TRY_ENTER:
		return "OP_TRY_ENTER";
	case OpCode::OP_TRY_EXIT:
		return "OP_TRY_EXIT";
	case OpCode::OP_CATCH:
		return "OP_CATCH";
	case OpCode::OP_RETHROW:
		return "OP_RETHROW";
	case OpCode::OP_END_FINALLY:
		return "OP_END_FINALLY";
	case OpCode::OP_CHECK_TYPE:
		return "OP_CHECK_TYPE";
	case OpCode::OP_SET_LOCAL_POP:
		return "OP_SET_LOCAL_POP";
	case OpCode::OP_ARITH_LOCAL:
		return "OP_ARITH_LOCAL";
	case OpCode::OP_POP_JUMP_IF_FALSE:
		return "OP_POP_JUMP_IF_FALSE";
	case OpCode::OP_INCDEC:
		return "OP_INCDEC";
	case OpCode::OP_UNPACK_N:
		return "OP_UNPACK_N";
	case OpCode::OP_JUMP_IF_NOT_OBJECT:
		return "OP_JUMP_IF_NOT_OBJECT";
	case OpCode::OP_BIND_ALIAS:
		return "OP_BIND_ALIAS";
	case OpCode::OP_IS_IN_CONST:
		return "OP_IS_IN_CONST";
	case OpCode::OP_BUILD_LIST_CONST:
		return "OP_BUILD_LIST_CONST";
	case OpCode::OP_JUMP_SET_OR:
		return "OP_JUMP_SET_OR";
	case OpCode::OP_JUMP_SET_AND:
		return "OP_JUMP_SET_AND";
	case OpCode::OP_SET_OR:
		return "OP_SET_OR";
	case OpCode::OP_SET_AND:
		return "OP_SET_AND";
	case OpCode::OP_SET_XOR:
		return "OP_SET_XOR";
	case OpCode::OP_WIDE:
		return "OP_WIDE";
	case OpCode::OP_UNPACK_STREAMS:
		return "OP_UNPACK_STREAMS";
	case OpCode::OP_POP_UNDER:
		return "OP_POP_UNDER";
	case OpCode::OP_REF_INDEX_ARG:
		return "OP_REF_INDEX_ARG";
	case OpCode::OP_UNPACK_DICT_REF:
		return "OP_UNPACK_DICT_REF";
	case OpCode::OP_SPREAD_ARG:
		return "OP_SPREAD_ARG";
	case OpCode::OP_SPREAD_EXPAND:
		return "OP_SPREAD_EXPAND";
	case OpCode::OP_Q_GET2:
		return "OP_Q_GET2";
	case OpCode::OP_Q_LL_BIN:
		return "OP_Q_LL_BIN";
	case OpCode::OP_Q_LK_BIN:
		return "OP_Q_LK_BIN";
	case OpCode::OP_Q_LL_CMPJ:
		return "OP_Q_LL_CMPJ";
	case OpCode::OP_Q_LK_CMPJ:
		return "OP_Q_LK_CMPJ";
	case OpCode::OP_Q_CMPJ:
		return "OP_Q_CMPJ";
	case OpCode::OP_Q_BIN_SC_SLP:
		return "OP_Q_BIN_SC_SLP";
	case OpCode::OP_Q_BIN_SC_CT_SLP:
		return "OP_Q_BIN_SC_CT_SLP";
	case OpCode::OP_Q_SC_SLP:
		return "OP_Q_SC_SLP";
	case OpCode::OP_Q_SC_CT_SLP:
		return "OP_Q_SC_CT_SLP";
	case OpCode::OP_Q_POP_LOOP:
		return "OP_Q_POP_LOOP";
	case OpCode::OP_Q_GETVAR_CALL:
		return "OP_Q_GETVAR_CALL";
	default:
		return "UNKNOWN";
	}
}

void throwDeadReference() {
	throw ReferenceError("the reference is dead: the element, field, key or variable it pointed to no longer exists", 0, 0);
}
Value *deadRefTarget() {
	Value &tomb = taskCtx().tomb;
	tomb = Value::NoType(); // fresh each time, so a write through a dead reference never leaks into a read
	return &tomb;
}

Value *VectorRefObject::get_ptr() {
	auto vecStrong = vec.lock();
	if (!vecStrong) // the vector is gone (replaced, freed, or the garbage collector cut the cycle)
		return deadRefTarget();
	auto *vo = static_cast<VectorObject *>(vecStrong.get());
	auto &el = vo->elements;
	if (vo->gen != gen || index < 0 || index >= (int)el.size())
		return deadRefTarget();
	return &el[index];
}

// Vectors hold 64-bit ints or floats (ruling 11, 2026-12-14): one float element makes every element a float (`<1, 2.5>` is `<1.0, 2.5>`),
// and an int element that does not fit 64 bits raises OverflowError instead of growing into a bigint
void normalizeVectorElements(std::vector<Value> &elems) {
	bool anyFloat = false, anyBig = false;
	for (const Value &e : elems) {
		anyFloat = anyFloat || e.type == ValueType::FLOAT;
		anyBig = anyBig || e.type == ValueType::BIGINT;
	}
	if (anyBig && !anyFloat)
		throw OverflowError("an int element of a vector must fit 64 bits (a result outgrew the int range)", 0, 0);
	if (!anyFloat)
		return;
	for (Value &e : elems)
		if (e.type == ValueType::INT || e.type == ValueType::BIGINT) {
			Value f = Value::Float(e.asFloat());
			f.isConst = e.isConst;
			f.isLocked = e.isLocked;
			e = f;
		}
}
