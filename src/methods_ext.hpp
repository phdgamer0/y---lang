#pragma once
// Extended standard-library methods (list, tuple, string, dict, set, numbers).
// Resolve_methods asks extDispatch first; a name that is not in these tables falls through to the older code in methods.cpp.
#include "ylang/vm.hpp"
#include "ylang/diagnostics.hpp"
#include "objects.hpp"
#include "types.hpp"
#include "ylang/fixed.hpp"
#include <unordered_map>

inline const char *fwNameOf(const Value &v) {
	static const char *n[] = {"", "int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64", "float32", "float64"};
	return n[v.fw & 0x0F];
}
struct XCtx {
	Interpreter &in;
	MethodCallExpr *m;
	Value &self;
	bool constView;
	vector<Value> a;		// evaluated arguments
	bool declined = false; // the handler leaves the call to the older code (same name, different argument kinds)
	XCtx(Interpreter &i, MethodCallExpr *mc, Value &s, bool cv) : in(i), m(mc), self(s), constView(cv) {}

	template <class E> [[noreturn]] void fail(const string &msg) const { throw E(msg, m->line, m->col); }
	string recv() const { return string(self.type == ValueType::FIXED ? fwNameOf(self) : typeName(self.type)) + "." + m->method + "()"; }
	void argc(size_t lo, size_t hi) const;
	void mut() const;
	long long intArg(size_t i, const char *what) const;
	// MemoryError when n units of `unit` elements would be absurdly large (a user-supplied size or repeat count)
	void sizeCap(long long n, size_t unit = 1) const {
		if (n > 0 && unit && (unsigned long long)n > 500000000ULL / unit)
			throw MemoryError("result would be too large (" + std::to_string(n) + " x " + std::to_string(unit) + ")", m->line, m->col);
	}
	double numArg(size_t i, const char *what) const;
	const string &strArg(size_t i, const char *what) const;
	Value fnArg(size_t i) const;
	vector<Value> iter(size_t i, const char *what) const; // list/tuple/set/range/string/vector as a vector
	Value call(const Value &fn, const vector<Value> &args);
	Value elem(const Value &v) const; // an element handed to a callback: an object of a const collection stays const in it, as in a `for` loop (ruling of 30 Dec 2026)
	bool test(const Value &fn, const Value &v) { return call(fn, {v}).isTruthy(); }
	bool less(const Value &x, const Value &y) const;
	const std::vector<Value> &seq() const; // elements of the list or tuple receiver
	std::vector<Value> &elems() const;	  // the list receiver's storage
	Value same(const vector<Value> &v) const { return self.type == ValueType::TUPLE ? Value::Tuple(v) : Value::List(v); }
	string &str() const { return static_cast<StringObject *>(self.ref.get())->value; }
	ValueMap &dict() const { return static_cast<DictObject *>(self.ref.get())->items; }
	ValueSet &set() const { return static_cast<SetObject *>(self.ref.get())->elements; }
	void checkWrite(const Value &v) const { checkElementWrite(self, v, m->line, m->col); }
	void checkWrite(const Value &k, const Value &v) const { checkDictWrite(self, k, v, m->line, m->col); }
};

using XFn = Value (*)(XCtx &);
using XTable = std::unordered_map<string, XFn>;
const XTable &extListTable();
const XTable &extTupleTable();
const XTable &extStringTable();
const XTable &extDictTable();
const XTable &extSetTable();
const XTable &extNumberTable();
const XTable &extFileTable(); // src/stdlib/filestream.cpp
bool extFileCall(Interpreter &in, Value file, const char *name, size_t n, const std::function<const Value &(size_t)> &arg, int line, int col, Value &out);
long long fileSizeOf(FileObject *f, int l, int c); // length(file)
Value fileLines(FileObject *f, int l, int c);		 // for line in file
const XTable &extBytesTable(); // src/methods_bytes.cpp
Value bytesConstruct(const vector<Value> &args, int l, int c); // bytes(), bytes(n), bytes(iterable), bytes(str)
const XTable &extFixedTable(); // wrapping_ / checked_ / saturating_ / overflowing_ add sub mul neg shl on fixed-width ints
const vector<string> &extMethodNames(const string &kind);
bool extDispatch(Interpreter &in, MethodCallExpr *m, Value &target, bool constView, Value &out);

// numeric helpers shared with the Math module and the built-in functions
bool isNum(const Value &v); // int, bigint or float
inline bool isNumEl(const Value &v) { return isNum(v) || (v.type == ValueType::FIXED && fwKind(v) != FW_PTR); } // an element that sum(), product(), cumsum() take
inline Value numSeed(int n) { Value v = Value::Int(n); v.fw = 0x40; return v; } // FW_LITERAL: an int literal, which takes the type of the first fixed-width number added to it
// the sum (n = 0) or product (n = 1) of no elements of the type `e`: a number of that type (`float`, `uint8`), an empty list for a list, an int for any other
inline Value zeroOf(const std::shared_ptr<TypeSpec> &e, int n) {
	if (!e || !e->alts.empty()) return Value::Int(n);
	if (e->base == ValueType::FIXED && e->fw != FW_PTR) return fwIsFloat(e->fw) ? Value::FixedFloat(e->fw, n) : Value::Fixed(e->fw, n);
	if (e->base == ValueType::LIST && n == 0) {
		Value r = Value::List({});
		static_cast<ListObject *>(r.ref.get())->elemSpec = e;
		return r;
	}
	return e->base == ValueType::FLOAT ? Value::Float(n) : Value::Int(n);
}
// what the sum or product of a list, set or tuple starts from; without elements it is the result
inline Value seqStart(const Value &v, int n) {
	const TypeSpec *t = nullptr;
	bool empty = true;
	if (v.type == ValueType::LIST) {
		auto *o = static_cast<ListObject *>(v.ref.get());
		empty = o->elements.empty(), t = o->elemSpec.get();
	} else if (v.type == ValueType::SET) {
		auto *o = static_cast<SetObject *>(v.ref.get());
		empty = o->elements.empty(), t = o->elemSpec.get();
	} else if (v.type == ValueType::TUPLE) empty = static_cast<TupleObject *>(v.ref.get())->elements.empty();
	return !empty ? numSeed(n) : t && t->args.size() == 1 ? zeroOf(t->args[0], n) : Value::Int(n);
}
Value numAdd(const Value &a, const Value &b);
Value roundIntDigits(const Value &v, long long k); // an int or BigInt rounded to k digits left of the point, half away from zero
Value numMul(const Value &a, const Value &b);
Value numFactorial(long long n);
long long gcdLL(long long a, long long b);
string reprOf(const Value &v);
bool iterToVec(const Value &v, vector<Value> &out); // list/tuple/set/range/string/vector; false when not iterable
bool isPrime64(unsigned long long n);
Value numSub(const Value &a, const Value &b);
void registerExtBuiltins(Interpreter &in);
void registerMathExt(const std::function<void(string, NativeFunc, const char *)> &define, const std::function<void(string, Value)> &defineValue);
