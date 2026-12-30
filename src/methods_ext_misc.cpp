#include "ylang/int128.hpp"
#include "methods_ext.hpp"
#include <numeric>

#define XF(...) [](XCtx &x) -> Value { __VA_ARGS__ }
using DictMap = ValueMap;
using SetSet = ValueSet;
static string tn(const Value &v) { return v.type == ValueType::BIGINT ? string("a big int") : string(typeName(v.type)) + "()"; }

// ---------------- dict ----------------
static DictMap &dictArg(XCtx &x, size_t i) {
	if (x.a[i].type != ValueType::DICT)
		x.fail<TypeError>(x.recv() + " needs a dict, got " + tn(x.a[i]));
	return static_cast<DictObject *>(x.a[i].ref.get())->items;
}
static Value keyOf(XCtx &x, bool wantMax) {
	x.argc(0, 0);
	auto &d = x.dict();
	if (d.empty())
		x.fail<EmptyContainerError>(x.recv() + " on an empty dict");
	const std::pair<Value, Value> *best = nullptr;
	for (auto &kv : d)
		if (!best || (wantMax ? x.less(best->second, kv.second) : x.less(kv.second, best->second)))
			best = &kv;
	return dictKeyOut(best->first);
}
static Value pairsOf(XCtx &x, bool byValue, bool values) { // sorted_keys / sorted_by_value
	x.argc(0, 1);
	bool rev = x.a.empty() ? false : x.a[0].asBool();
	vector<std::pair<Value, Value>> kv(x.dict().begin(), x.dict().end());
	auto less = [&](auto &p, auto &q) { return byValue ? x.less(p.second, q.second) : x.less(p.first, q.first); };
	if (rev)
		stableSort(kv, [&](auto &p, auto &q) { return less(q, p); }); // descending and stable: equal values keep their order
	else
		stableSort(kv, less);
	vector<Value> out;
	out.reserve(kv.size());
	for (auto &p : kv)
		out.push_back(values ? Value::Tuple({p.first, p.second}) : dictKeyOut(p.first));
	return Value::List(out);
}
static Value quant(XCtx &x, int kind) { // 0 any, 1 all, 2 count: f(key, value)
	x.argc(1, 1);
	Value f = x.fnArg(0);
	long long n = 0;
	for (auto &kv : vector<std::pair<Value, Value>>(x.dict().begin(), x.dict().end())) {
		bool t = x.call(f, {kv.first, kv.second}).isTruthy();
		if (kind == 0 && t) return Value::Bool(true);
		if (kind == 1 && !t) return Value::Bool(false);
		n += t;
	}
	return kind == 2 ? Value::Int(n) : Value::Bool(kind == 1);
}
const XTable &extDictTable() {
	static const XTable t = {
		{"get_or_insert", XF(x.mut(); x.argc(2, 2); auto &d = x.dict(); auto it = d.find(x.a[0]); if (it != d.end()) return it->second; x.checkWrite(x.a[0], x.a[1]); ownStored(x.a[1]); dictSlot(d, x.a[0]) = x.a[1]; return x.a[1];)},
		{"merge", XF(x.mut(); x.argc(1, 1); auto o = dictArg(x, 0); for (auto &kv : o) x.checkWrite(kv.first, kv.second); for (auto &kv : o) dictSlot(x.dict(), kv.first) = kv.second; return x.self;)},
		{"merge_with", XF(x.mut(); x.argc(2, 2); auto o = dictArg(x, 0); Value f = x.fnArg(1);
			for (auto &kv : o) { auto it = x.dict().find(kv.first); Value r = it == x.dict().end() ? kv.second : x.call(f, {it->second, kv.second}); x.checkWrite(kv.first, r); dictSlot(x.dict(), kv.first) = r; }
			return x.self;)},
		{"invert", XF(x.argc(0, 0); DictMap out; for (auto &kv : x.dict()) dictSlot(out, kv.second) = dictKeyOut(kv.first); return Value::Dict(out);)},
		{"filter_keys", XF(x.argc(1, 1); Value f = x.fnArg(0); DictMap out; for (auto &kv : vector<std::pair<Value, Value>>(x.dict().begin(), x.dict().end())) if (x.test(f, kv.first)) out[kv.first] = kv.second; return Value::Dict(out);)},
		{"filter_values", XF(x.argc(1, 1); Value f = x.fnArg(0); DictMap out; for (auto &kv : vector<std::pair<Value, Value>>(x.dict().begin(), x.dict().end())) if (x.test(f, kv.second)) out[kv.first] = kv.second; return Value::Dict(out);)},
		{"map_values", XF(x.argc(1, 1); Value f = x.fnArg(0); DictMap out; for (auto &kv : vector<std::pair<Value, Value>>(x.dict().begin(), x.dict().end())) out[kv.first] = x.call(f, {kv.second}); return Value::Dict(out);)},
		{"map_keys", XF(x.argc(1, 1); Value f = x.fnArg(0); DictMap out; for (auto &kv : vector<std::pair<Value, Value>>(x.dict().begin(), x.dict().end())) out[x.call(f, {kv.first})] = kv.second; return Value::Dict(out);)},
		{"find_key", XF(x.argc(1, 1); for (auto &kv : x.dict()) if (kv.second.strictEquals(x.a[0])) return dictKeyOut(kv.first); return Value::None();)},
		{"has_value", XF(x.argc(1, 1); for (auto &kv : x.dict()) if (kv.second.strictEquals(x.a[0])) return Value::Bool(true); return Value::Bool(false);)},
		{"has_key", XF(x.argc(1, 1); return Value::Bool(x.dict().count(x.a[0]) > 0);)},
		{"key_of_max", XF(return keyOf(x, true);)},
		{"key_of_min", XF(return keyOf(x, false);)},
		{"sorted_keys", XF(return pairsOf(x, false, false);)},
		{"sorted_by_value", XF(return pairsOf(x, true, true);)},
		{"to_list", XF(x.argc(0, 0); vector<Value> out; for (auto &kv : x.dict()) out.push_back(Value::Tuple({kv.first, kv.second})); return Value::List(out);)},
		{"any", XF(return quant(x, 0);)},
		{"all", XF(return quant(x, 1);)},
		{"count", XF(return quant(x, 2);)},
		{"is_empty", XF(x.argc(0, 0); return Value::Bool(x.dict().empty());)},
		{"copy", XF(x.argc(0, 0); return Value::Dict(x.dict());)},
	};
	return t;
}

// ---------------- set ----------------
static Value setQuant(XCtx &x, int kind) { // 0 any, 1 all
	x.argc(0, 1);
	Value f = x.a.empty() ? Value::None() : x.fnArg(0);
	for (auto &e : vector<Value>(x.set().begin(), x.set().end())) {
		bool t = x.a.empty() ? e.isTruthy() : x.test(f, e);
		if (kind == 0 && t) return Value::Bool(true);
		if (kind == 1 && !t) return Value::Bool(false);
	}
	return Value::Bool(kind == 1);
}
static Value setExtreme(XCtx &x, int what) { // 0 min, 1 max, 2 sum
	x.argc(0, 0);
	auto &s = x.set();
	if (s.empty() && what != 2)
		x.fail<EmptyContainerError>(x.recv() + " on an empty set");
	Value acc = emptyFloatSeq(x.self) ? Value::Float(0.0) : Value::Int(0);
	const Value *best = nullptr;
	for (auto &e : s) {
		if (what == 2) {
			if (!isNum(e))
				x.fail<TypeError>(x.recv() + " needs numeric elements, got " + tn(e));
			acc = numAdd(acc, e);
		} else if (!best || (what == 0 ? x.less(e, *best) : x.less(*best, e)))
			best = &e;
	}
	return what == 2 ? acc : *best;
}
static Value subsetTest(XCtx &x, int what) { // 0 subset, 1 superset, 2 disjoint
	x.argc(1, 1);
	if (x.a[0].type != ValueType::SET)
		x.fail<TypeError>(x.recv() + " needs a set, got " + tn(x.a[0]));
	auto &o = static_cast<SetObject *>(x.a[0].ref.get())->elements;
	auto &s = x.set();
	if (what == 2) {
		for (auto &e : s) if (o.count(e)) return Value::Bool(false);
		return Value::Bool(true);
	}
	auto &small = what == 0 ? s : o;
	auto &big = what == 0 ? o : s;
	for (auto &e : small) if (!big.count(e)) return Value::Bool(false);
	return Value::Bool(true);
}
const XTable &extSetTable() {
	static const XTable t = {
		{"is_subset", XF(return subsetTest(x, 0);)},
		{"is_superset", XF(return subsetTest(x, 1);)},
		{"is_disjoint", XF(return subsetTest(x, 2);)},
		{"add_all", XF(x.mut(); x.argc(1, 1); auto v = x.iter(0, "items"); for (auto &e : v) x.checkWrite(e); for (auto &e : v) x.set().insert(e); return x.self;)},
		{"remove_all", XF(x.mut(); x.argc(1, 1); for (auto &e : x.iter(0, "items")) x.set().erase(e); return x.self;)},
		{"filter", XF(x.argc(1, 1); Value f = x.fnArg(0); SetSet out; for (auto &e : vector<Value>(x.set().begin(), x.set().end())) if (x.test(f, e)) out.insert(e); return Value::Set(out);)},
		{"any", XF(return setQuant(x, 0);)},
		{"all", XF(return setQuant(x, 1);)},
		{"to_list", XF(x.argc(0, 0); vector<Value> v(x.set().begin(), x.set().end());
			try { auto s = v; stableSort(s, [&](const Value &p, const Value &q) { return x.less(p, q); }); v = std::move(s); } catch (LangError &) {} // not comparable: insertion order
			return Value::List(v);)},
		{"is_empty", XF(x.argc(0, 0); return Value::Bool(x.set().empty());)},
		{"min", XF(return setExtreme(x, 0);)},
		{"max", XF(return setExtreme(x, 1);)},
		{"sum", XF(return setExtreme(x, 2);)},
		{"copy", XF(x.argc(0, 0); return Value::Set(x.set());)},
	};
	return t;
}

// ---------------- numbers ----------------
static bool numLess(XCtx &x, const Value &a, const Value &b) { // whole numbers exactly, also above 2**53
	return a.type == ValueType::FLOAT || b.type == ValueType::FLOAT ? a.asFloat() < b.asFloat() : x.less(a, b);
}
static bool isF(XCtx &x) { return x.self.type == ValueType::FLOAT; }
static long long reqInt(XCtx &x) {
	if (x.self.type != ValueType::INT)
		x.fail<TypeError>(x.recv() + " needs an int" + (x.self.type == ValueType::BIGINT ? " that fits in 64 bits" : "") + ", got " + (x.self.type == ValueType::FLOAT ? "float()" : "a big int"));
	return x.self.iVal;
}
static long long reqIntArg(XCtx &x, size_t i, const char *what) {
	if (x.a[i].type != ValueType::INT)
		x.fail<TypeError>(x.recv() + " needs an int for '" + what + "', got " + tn(x.a[i]));
	return x.a[i].iVal;
}
Value floorToInt(double q); // vm_ops.cpp
static Value fromD(double d) { return std::fabs(d) < 9.2e18 ? Value::Int((long long)d) : floorToInt(d); } // beyond 64 bits a bigint, as round() and Math.Floor give
static Value rounder(XCtx &x, double (*f)(double)) {
	x.argc(0, 0);
	if (!isF(x)) return x.self;
	double v = x.self.fVal;
	if (std::isnan(v) || std::isinf(v))
		x.fail<ValueError>(x.recv() + " needs a finite number");
	return fromD(f(v));
}
bool isPrime64(unsigned long long n) {
	if (n < 2) return false;
	for (unsigned long long p : {2ULL, 3ULL, 5ULL, 7ULL, 11ULL, 13ULL, 17ULL, 19ULL, 23ULL, 29ULL, 31ULL, 37ULL}) {
		if (n % p == 0) return n == p;
	}
	auto mulmod = [](unsigned long long a, unsigned long long b, unsigned long long m) { return (unsigned long long)((y_u128)a * b % m); };
	auto powmod = [&](unsigned long long b, unsigned long long e, unsigned long long m) { unsigned long long r = 1; b %= m; while (e) { if (e & 1) r = mulmod(r, b, m); b = mulmod(b, b, m); e >>= 1; } return r; };
	unsigned long long d = n - 1; int s = 0;
	while (d % 2 == 0) { d /= 2; s++; }
	for (unsigned long long a : {2ULL, 3ULL, 5ULL, 7ULL, 11ULL, 13ULL, 17ULL, 19ULL, 23ULL, 29ULL, 31ULL, 37ULL}) { // deterministic for 64-bit n
		unsigned long long y = powmod(a, d, n);
		if (y == 1 || y == n - 1) continue;
		bool comp = true;
		for (int r = 1; r < s && comp; r++) { y = mulmod(y, y, n); if (y == n - 1) comp = false; }
		if (comp) return false;
	}
	return true;
}
static string digitsOf(const Value &v) { string s = valueToString(v); if (!s.empty() && s[0] == '-') s.erase(0, 1); return s; }
static string toBase(XCtx &x, long long base) {
	long long v = reqInt(x);
	if (v == 0) return "0";
	bool neg = v < 0;
	unsigned long long u = neg ? 0ULL - (unsigned long long)v : (unsigned long long)v;
	string s;
	for (; u; u /= base) { int d = (int)(u % base); s += (char)(d < 10 ? '0' + d : 'A' + d - 10); }
	if (neg) s += '-';
	std::reverse(s.begin(), s.end());
	return s;
}
static Value powM(XCtx &x) {
	x.argc(1, 1);
	if (!isNum(x.a[0]) || (x.self.type == ValueType::BIGINT && x.a[0].type != ValueType::INT))
		x.fail<TypeError>(x.recv() + " needs a number for 'n', got " + tn(x.a[0]));
	if (x.self.type != ValueType::FLOAT && x.a[0].type == ValueType::INT && x.a[0].iVal >= 0) {
		if (x.a[0].iVal > 100000)
			x.fail<ValueError>(x.recv() + " exponent too large: " + std::to_string(x.a[0].iVal));
		Value r = Value::Int(1), b = x.self;
		for (long long e = x.a[0].iVal; e; e >>= 1) { if (e & 1) r = numMul(r, b); if (e > 1) b = numMul(b, b); }
		return r;
	}
	return Value::Float(std::pow(x.self.asFloat(), x.a[0].asFloat()));
}
Value roundHalfAway(double v, long long digits, bool given, int l, int c); // stdlib/ext.cpp
static Value roundTo(XCtx &x) {
	x.argc(0, 1);
	if (x.a.empty()) return isF(x) ? (std::isfinite(x.self.fVal) ? fromD(std::round(x.self.fVal)) : (x.fail<ValueError>(x.recv() + " needs a finite number"), x.self)) : x.self;
	long long d = reqIntArg(x, 0, "digits");
	if (!isF(x) && d < 0) return roundIntDigits(x.self, d == LLONG_MIN ? LLONG_MAX : -d);
	if (x.self.type == ValueType::BIGINT) return x.self;
	double v = x.self.asFloat();
	if (!std::isfinite(v)) return x.self;
	if (d >= 0) { if (!isF(x)) return x.self; return roundHalfAway(v, d, true, 0, 0); }
	double p = std::pow(10.0, (double)std::min<long long>(-d, 300));
	return fromD(std::round(v / p) * p);
}
static Value toStr(XCtx &x) {
	x.argc(0, 1);
	if (x.a.empty()) return Value::String(valueToString(x.self));
	long long d = reqIntArg(x, 0, "digits");
	if (d < 0 || d > 100) x.fail<ValueError>(x.recv() + " digits must be between 0 and 100, got " + std::to_string(d));
	if (x.self.type == ValueType::BIGINT) return Value::String(valueToString(x.self) + (d ? "." + string(d, '0') : ""));
	char buf[512];
	std::snprintf(buf, sizeof buf, "%.*f", (int)d, x.self.asFloat());
	return Value::String(buf);
}
const XTable &extNumberTable() {
	static const XTable t = {
		{"abs", XF(x.argc(0, 0); if (x.self.type == ValueType::FLOAT) return Value::Float(std::fabs(x.self.fVal));
			if (x.self.type == ValueType::BIGINT) { auto *b = static_cast<BigIntObject *>(x.self.ref.get()); if (!b->isNegative) return x.self; return BigIntObject::sub(Value::Int(0), x.self); }
			long long v = x.self.iVal; return v >= 0 ? x.self : v == LLONG_MIN ? BigIntObject::sub(Value::Int(0), x.self) : Value::Int(-v);)},
		{"sign", XF(x.argc(0, 0); if (x.self.type == ValueType::BIGINT) return Value::Int(static_cast<BigIntObject *>(x.self.ref.get())->isNegative ? -1 : 1);
			double v = x.self.asFloat(); return Value::Int(v > 0 ? 1 : v < 0 ? -1 : 0);)},
		{"clamp", XF(x.argc(2, 2); x.numArg(0, "lo"); x.numArg(1, "hi"); if (numLess(x, x.a[1], x.a[0])) x.fail<ValueError>(x.recv() + " needs lo <= hi, got " + valueToString(x.a[0]) + " and " + valueToString(x.a[1]));
			if (numLess(x, x.self, x.a[0])) return x.a[0]; if (numLess(x, x.a[1], x.self)) return x.a[1]; return x.self;)},
		{"is_even", XF(x.argc(0, 0); if (x.self.type == ValueType::BIGINT) return Value::Bool(!(static_cast<BigIntObject *>(x.self.ref.get())->chunks[0] & 1)); return Value::Bool(reqInt(x) % 2 == 0);)},
		{"is_odd", XF(x.argc(0, 0); if (x.self.type == ValueType::BIGINT) return Value::Bool(static_cast<BigIntObject *>(x.self.ref.get())->chunks[0] & 1); return Value::Bool(reqInt(x) % 2 != 0);)},
		{"is_prime", XF(x.argc(0, 0); long long v = reqInt(x); return Value::Bool(v > 1 && isPrime64(v));)},
		{"is_nan", XF(x.argc(0, 0); return Value::Bool(isF(x) && std::isnan(x.self.fVal));)},
		{"is_inf", XF(x.argc(0, 0); return Value::Bool(isF(x) && std::isinf(x.self.fVal));)},
		{"is_integer", XF(x.argc(0, 0); return Value::Bool(!isF(x) || (std::isfinite(x.self.fVal) && x.self.fVal == std::floor(x.self.fVal)));)},
		{"floor", XF(return rounder(x, std::floor);)},
		{"ceil", XF(return rounder(x, std::ceil);)},
		{"trunc", XF(return rounder(x, std::trunc);)},
		{"round", XF(return roundTo(x);)},
		{"sqrt", XF(x.argc(0, 0); double v = x.self.asFloat(); if (v < 0) x.fail<MathError>(x.recv() + " of a negative number: " + valueToString(x.self)); return Value::Float(std::sqrt(v));)},
		{"pow", XF(return powM(x);)},
		{"gcd", XF(x.argc(1, 1); long long a = reqInt(x), b = reqIntArg(x, 0, "n"), g = gcdLL(a, b); return g < 0 ? numSub(Value::Int(0), Value::Int(g)) : Value::Int(g);)},
		{"lcm", XF(x.argc(1, 1); long long a = reqInt(x), b = reqIntArg(x, 0, "n"); if (!a || !b) return Value::Int(0); long long g = gcdLL(a, b); Value r = numMul(Value::Int(a / g), Value::Int(b));
			return r.asFloat() < 0 ? numSub(Value::Int(0), r) : r;)},
		{"factorial", XF(x.argc(0, 0); long long n = reqInt(x); if (n < 0) x.fail<ValueError>(x.recv() + " needs n >= 0, got " + std::to_string(n)); if (n > 20000) x.fail<ValueError>(x.recv() + " needs n <= 20000, got " + std::to_string(n)); return numFactorial(n);)},
		{"digits", XF(x.argc(0, 0); if (isF(x)) x.fail<TypeError>(x.recv() + " needs an int, got float()"); vector<Value> out; for (char c : digitsOf(x.self)) out.push_back(Value::Int(c - '0')); return Value::List(out);)},
		{"digit_sum", XF(x.argc(0, 0); if (isF(x)) x.fail<TypeError>(x.recv() + " needs an int, got float()"); long long s = 0; for (char c : digitsOf(x.self)) s += c - '0'; return Value::Int(s);)},
		{"bit_count", XF(x.argc(0, 0); long long v = reqInt(x); if (v < 0) x.fail<ValueError>(x.recv() + " needs n >= 0, got " + std::to_string(v)); return Value::Int(__builtin_popcountll(v));)},
		{"bit_length", XF(x.argc(0, 0); long long v = reqInt(x); unsigned long long u = v < 0 ? 0ULL - (unsigned long long)v : v; return Value::Int(u ? 64 - __builtin_clzll(u) : 0);)},
		{"to_binary", XF(x.argc(0, 0); return Value::String(toBase(x, 2));)},
		{"to_octal", XF(x.argc(0, 0); return Value::String(toBase(x, 8));)},
		{"to_hex", XF(x.argc(0, 0); return Value::String(toBase(x, 16));)},
		{"to_base", XF(x.argc(1, 1); long long b = reqIntArg(x, 0, "base"); if (b < 2 || b > 36) x.fail<ValueError>(x.recv() + " base must be between 2 and 36, got " + std::to_string(b)); return Value::String(toBase(x, b));)},
		{"times", XF(x.argc(1, 1); long long n = reqInt(x); Value f = x.fnArg(0); for (long long i = 0; i < n; i++) x.call(f, {Value::Int(i)}); return x.self;)},
		{"divmod", XF(x.argc(1, 1); long long a = reqInt(x), b = reqIntArg(x, 0, "n"); if (b == 0) x.fail<DivisionByZeroError>("divmod by zero");
			if (a == LLONG_MIN && b == -1) return Value::Tuple({BigIntObject::sub(Value::Int(0), Value::Int(a)), Value::Int(0)});
			long long q = a / b, r = a % b; if (r != 0 && ((r < 0) != (b < 0))) { q--; r += b; } return Value::Tuple({Value::Int(q), Value::Int(r)});)},
		{"is_between", XF(x.argc(2, 2); x.numArg(0, "lo"); x.numArg(1, "hi"); return Value::Bool(!(isF(x) && std::isnan(x.self.fVal)) && !std::isnan(x.a[0].asFloat()) && !std::isnan(x.a[1].asFloat()) && !numLess(x, x.self, x.a[0]) && !numLess(x, x.a[1], x.self));)},
		{"lerp", XF(x.argc(2, 2); double a = x.numArg(0, "a"), b = x.numArg(1, "b"); return Value::Float(a + (b - a) * x.self.asFloat());)},
		{"to_string", XF(return toStr(x);)},
		{"degrees", XF(x.argc(0, 0); return Value::Float(x.self.asFloat() * 180.0 / 3.141592653589793);)},
		{"radians", XF(x.argc(0, 0); return Value::Float(x.self.asFloat() * 3.141592653589793 / 180.0);)},
		{"percent_of", XF(x.argc(1, 1); double n = x.numArg(0, "n"); return Value::Float(x.self.asFloat() / 100.0 * n);)},
	};
	return t;
}
