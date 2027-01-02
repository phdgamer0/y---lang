#include "methods_ext.hpp"
#include "ylang/fixed.hpp"
#include <numeric>

static string tn(const Value &v) { return v.type == ValueType::BIGINT ? string("a big int") : string(typeName(v.type)) + "()"; }
static Value deref(Value v) {
	while (v.type == ValueType::REFERENCE && v.get_ptr_safe())
		v = *v.get_ptr_safe();
	return v;
}

// ---------------- shared helpers ----------------
bool isNum(const Value &v) { return v.type == ValueType::INT || v.type == ValueType::FLOAT || v.type == ValueType::BIGINT; }
long long gcdLL(long long a, long long b) { // negative when a or b is the smallest number: its absolute value is no long long
	a = a < 0 && a != LLONG_MIN ? -a : a;
	b = b < 0 && b != LLONG_MIN ? -b : b;
	while (b) {
		long long t = a % b;
		a = b;
		b = t;
	}
	return a;
}
Value numAdd(const Value &a, const Value &b) {
	if (a.type == ValueType::FIXED || b.type == ValueType::FIXED) return EvaluateConstBinary(TokenType::PLUS, a, b);
	if (a.type == ValueType::FLOAT || b.type == ValueType::FLOAT)
		return Value::Float(a.asFloat() + b.asFloat());
	if (a.type == ValueType::INT && b.type == ValueType::INT) {
		long long r = wrapAdd(a.iVal, b.iVal);
		if (((a.iVal ^ r) & (b.iVal ^ r)) < 0)
			return BigIntObject::add(a, b);
		return Value::Int(r);
	}
	return BigIntObject::add(a, b);
}
Value roundIntDigits(const Value &v, long long k) {
	string s = valueToString(v);
	bool neg = s[0] == '-';
	string d = neg ? s.substr(1) : s;
	string out;
	if ((size_t)std::min<long long>(k, 1000000) <= d.size()) {
		size_t keep = d.size() - (size_t)k;
		string head = keep ? d.substr(0, keep) : "0";
		if (d[keep] >= '5') { // the first dropped digit decides: 5 or more rounds away from zero
			int i = (int)head.size() - 1;
			while (i >= 0 && head[i] == '9')
				head[i--] = '0';
			if (i >= 0)
				head[i]++;
			else
				head.insert(head.begin(), '1');
		}
		out = head == "0" ? "0" : head + string((size_t)k, '0');
	} else
		out = "0";
	if (neg && out != "0")
		out = "-" + out;
	if (out.size() <= 18)
		return Value::Int(std::stoll(out));
	return Value::BigInt(out);
}
Value numSub(const Value &a, const Value &b) {
	if (a.type == ValueType::FIXED || b.type == ValueType::FIXED) return EvaluateConstBinary(TokenType::MINUS, a, b);
	if (a.type == ValueType::FLOAT || b.type == ValueType::FLOAT)
		return Value::Float(a.asFloat() - b.asFloat());
	if (a.type == ValueType::INT && b.type == ValueType::INT) {
		long long r = wrapSub(a.iVal, b.iVal);
		if (((a.iVal ^ b.iVal) & (a.iVal ^ r)) < 0)
			return BigIntObject::sub(a, b);
		return Value::Int(r);
	}
	return BigIntObject::sub(a, b);
}
Value numMul(const Value &a, const Value &b) {
	if (a.type == ValueType::FIXED || b.type == ValueType::FIXED) return EvaluateConstBinary(TokenType::STAR, a, b);
	if (a.type == ValueType::FLOAT || b.type == ValueType::FLOAT)
		return Value::Float(a.asFloat() * b.asFloat());
	if (a.type == ValueType::INT && b.type == ValueType::INT) {
		long long r;
		if (__builtin_mul_overflow(a.iVal, b.iVal, &r))
			return BigIntObject::mul(a, b);
		return Value::Int(r);
	}
	return BigIntObject::mul(a, b);
}
Value numFactorial(long long n) {
	Value r = Value::Int(1);
	for (long long i = 2; i <= n; i++)
		r = numMul(r, Value::Int(i));
	return r;
}
string reprOf(const Value &v) {
	string custom;
	if (v.type == ValueType::INSTANCE && instanceInspectHook && instanceInspectHook(v, custom))
		return custom;
	if (v.type != ValueType::STRING)
		return valueToString(v);
	string out = "\"";
	for (char c : v.asString()) {
		switch (c) {
		case '"': out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\n': out += "\\n"; break;
		case '\t': out += "\\t"; break;
		case '\r': out += "\\r"; break;
		default: out += c;
		}
	}
	return out + "\"";
}

// ---------------- XCtx ----------------
void XCtx::argc(size_t lo, size_t hi) const {
	if (a.size() < lo)
		fail<MissingArgumentError>(recv() + " takes " + (lo == hi ? "" : "at least ") + std::to_string(lo) + " argument" + (lo == 1 ? "" : "s") + ", got " + std::to_string(a.size()));
	if (a.size() > hi)
		fail<TooManyArgumentsError>(recv() + " takes " + (lo == hi ? "" : "at most ") + std::to_string(hi) + " argument" + (hi == 1 ? "" : "s") + ", got " + std::to_string(a.size()));
}
void XCtx::mut() const {
	if (self.isConst || constView)
		fail<ConstError>("Cannot call mutating method '" + m->method + "' on const object");
	// every mutating list method here removes, repeats or reorders elements: references to positions made before are dead
	if (self.type == ValueType::LIST)
		static_cast<ListObject *>(self.ref.get())->elements.gen++;
}
long long XCtx::intArg(size_t i, const char *what) const {
	if (a[i].type != ValueType::INT)
		fail<TypeError>(recv() + " needs an int for '" + what + "', got " + tn(a[i]));
	return a[i].iVal;
}
double XCtx::numArg(size_t i, const char *what) const {
	if (a[i].type != ValueType::INT && a[i].type != ValueType::FLOAT && a[i].type != ValueType::BIGINT)
		fail<TypeError>(recv() + " needs a number for '" + what + "', got " + tn(a[i]));
	return a[i].asFloat();
}
const string &XCtx::strArg(size_t i, const char *what) const {
	if (a[i].type != ValueType::STRING)
		fail<TypeError>(recv() + " needs a string for '" + what + "', got " + tn(a[i]));
	return a[i].asString();
}
Value XCtx::fnArg(size_t i) const {
	if (a[i].type != ValueType::FUNCTION && a[i].type != ValueType::NATIVE_FUNCTION)
		fail<TypeError>(recv() + " needs a function or lambda, got " + tn(a[i]));
	return a[i];
}
bool iterToVec(const Value &v, vector<Value> &out) {
	switch (v.type) {
	case ValueType::LIST: out = static_cast<ListObject *>(v.ref.get())->elements; return true;
	case ValueType::TUPLE: out = static_cast<TupleObject *>(v.ref.get())->elements; return true;
	case ValueType::BYTES:
		out.clear();
		for (uint8_t b : bytesOf(v))
			out.push_back(Value::Fixed(FW_U8, b));
		return true;
	case ValueType::VECTOR: out = static_cast<VectorObject *>(v.ref.get())->elements; return true;
	case ValueType::SET: {
		auto &s = static_cast<SetObject *>(v.ref.get())->elements;
		out.assign(s.begin(), s.end());
		return true;
	}
	case ValueType::STRING:
		out.clear();
		for (char c : v.asString())
			out.push_back(Value::String(string(1, c)));
		return true;
	case ValueType::RANGE: {
		auto *r = static_cast<RangeObject *>(v.ref.get());
		out.clear();
		if (!r->isValid)
			return true;
		long long rk = 0; // ruling 10: start + step * k
		double cur = rangeNth(r, 0);
		while (r->step > 0 ? (r->endInclusive ? cur <= r->end : cur < r->end) : (r->endInclusive ? cur >= r->end : cur > r->end)) {
			out.push_back(r->isFloat ? Value::Float(cur) : Value::Int((long long)cur));
			cur = rangeNth(r, ++rk);
		}
		return true;
	}
	default: return false;
	}
}
vector<Value> XCtx::iter(size_t i, const char *what) const {
	vector<Value> out;
	if (!iterToVec(a[i], out))
		fail<TypeError>(recv() + " needs an iterable (list, tuple, set, range, string) for '" + what + "', got " + tn(a[i]));
	return out;
}
Value XCtx::call(const Value &fn, const vector<Value> &args) {
	if (args.size() == 1 && args[0].type == ValueType::INSTANCE)
		if (Value e = elem(args[0]); e.frozen)
			return in.callFunction(fn, &e, 1, m->line, m->col);
	return in.callFunction(fn, args.data(), args.size(), m->line, m->col);
}
Value XCtx::elem(const Value &v) const {
	Value e = v;
	if (e.type == ValueType::INSTANCE && (constView || self.isConst || self.frozen) && self.type != ValueType::TUPLE)
		e.frozen = true;
	return e;
}
bool XCtx::less(const Value &x, const Value &y) const {
	auto mRes = [this](MethodCallExpr *e) { return in.Resolve_methods(e); };
	auto iRes = [this](std::string lib, std::vector<std::string> sym, std::shared_ptr<Env> te) { in.resolveImport(lib, sym, te); };
	return lessValue(x, y, in.env, mRes, iRes);
}
const std::vector<Value> &XCtx::seq() const {
	if (self.type == ValueType::TUPLE)
		return static_cast<TupleObject *>(self.ref.get())->elements;
	return static_cast<ListObject *>(self.ref.get())->elements;
}
std::vector<Value> &XCtx::elems() const { return static_cast<ListObject *>(self.ref.get())->elements; }

// a method of extFileTable with its arguments already evaluated (the native backend's ys::call_method); false: the older code has the method
bool extFileCall(Interpreter &in, Value file, const char *name, size_t n, const std::function<const Value &(size_t)> &arg, int line, int col, Value &out) {
	const XTable &t = extFileTable();
	auto it = t.find(name);
	if (it == t.end())
		return false;
	MethodCallExpr m(nullptr, name, {});
	m.line = line;
	m.col = col;
	XCtx x(in, &m, file, false);
	x.a.reserve(n);
	for (size_t i = 0; i < n; i++)
		x.a.push_back(deref(arg(i)));
	out = it->second(x);
	return !x.declined;
}
bool extDispatch(Interpreter &in, MethodCallExpr *m, Value &target, bool cv, Value &out) {
	const XTable *t = nullptr;
	switch (target.type) {
	case ValueType::LIST: t = &extListTable(); break;
	case ValueType::TUPLE: t = &extTupleTable(); break;
	case ValueType::STRING: t = &extStringTable(); break;
	case ValueType::DICT: t = &extDictTable(); break;
	case ValueType::SET: t = &extSetTable(); break;
	case ValueType::FILE: t = &extFileTable(); break;
	case ValueType::BYTES: t = &extBytesTable(); break;
	case ValueType::INT:
	case ValueType::BIGINT:
	case ValueType::FLOAT: t = &extNumberTable(); break;
	case ValueType::FIXED: { // the overflow-style methods first; every other number method runs on the plain value and its result keeps or loses the kind (fixedResult)
		auto ft = extFixedTable().find(m->method);
		if (ft != extFixedTable().end()) {
			XCtx x(in, m, target, cv);
			for (auto *e : m->args)
				x.a.push_back(deref(in.eval(e)));
			out = ft->second(x);
			return true;
		}
		auto nt = extNumberTable().find(m->method);
		if (nt == extNumberTable().end())
			return false;
		Value plain = fixedToPlain(target);
		XCtx x(in, m, plain, cv);
		for (auto *e : m->args)
			x.a.push_back(deref(in.eval(e)));
		Value r = nt->second(x);
		if (x.declined)
			return false;
		out = fixedResult(m->method, fwKind(target), r);
		return true;
	}
	default: return false;
	}
	auto it = t->find(m->method);
	if (it == t->end())
		return false;
	XCtx x(in, m, target, cv);
	for (auto *e : m->args)
		x.a.push_back(deref(in.eval(e)));
	Value r = it->second(x);
	if (x.declined)
		return false;
	out = std::move(r);
	return true;
}

const vector<string> &extMethodNames(const string &kind) {
	static std::map<string, vector<string>> cache;
	auto it = cache.find(kind);
	if (it != cache.end())
		return it->second;
	const XTable *t = kind == "list" ? &extListTable() : kind == "tuple" ? &extTupleTable() : kind == "string" ? &extStringTable() : kind == "dict" ? &extDictTable() : kind == "set" ? &extSetTable() : kind == "int" ? &extNumberTable() : kind == "file" ? &extFileTable() : kind == "bytes" ? &extBytesTable() : nullptr;
	vector<string> names;
	if (t)
		for (auto &p : *t)
			names.push_back(p.first);
	std::sort(names.begin(), names.end());
	return cache[kind] = names;
}

// ---------------- list / tuple ----------------
#define XF(...) [](XCtx &x) -> Value { __VA_ARGS__ }
static vector<double> numbers(XCtx &x) {
	vector<double> out;
	for (auto &v : x.seq()) {
		if (!isNum(v))
			x.fail<TypeError>(x.recv() + " needs numeric elements, got " + tn(v));
		out.push_back(v.asFloat());
	}
	return out;
}
static Value firstOrLast(XCtx &x, bool first) {
	x.argc(0, 0);
	auto &s = x.seq();
	if (s.empty())
		x.fail<EmptyContainerError>(x.recv() + " on an empty " + typeName(x.self.type));
	return first ? s.front() : s.back();
}
static Value pickBy(XCtx &x, bool wantMax) {
	x.argc(1, 1);
	Value f = x.fnArg(0);
	auto v = x.seq();
	if (v.empty())
		x.fail<EmptyContainerError>(x.recv() + " on an empty " + typeName(x.self.type));
	size_t best = 0;
	Value bestKey = x.call(f, {v[0]});
	for (size_t i = 1; i < v.size(); i++) {
		Value k = x.call(f, {v[i]});
		if (wantMax ? x.less(bestKey, k) : x.less(k, bestKey)) {
			best = i;
			bestKey = k;
		}
	}
	return v[best];
}
// any/all/none with an optional predicate: kind 0 any, 1 all, 2 none
static Value quantifier(XCtx &x, int kind) {
	x.argc(0, 1);
	Value f = x.a.empty() ? Value::None() : x.fnArg(0);
	for (auto &e : vector<Value>(x.seq())) {
		bool t = x.a.empty() ? e.isTruthy() : x.test(f, e);
		if (kind == 0 && t) return Value::Bool(true);
		if (kind == 1 && !t) return Value::Bool(false);
		if (kind == 2 && t) return Value::Bool(false);
	}
	return Value::Bool(kind != 0);
}
static Value fold(XCtx &x, Value acc, const Value &f, size_t from, bool collect, vector<Value> *trail) {
	auto v = x.seq();
	for (size_t i = from; i < v.size(); i++) {
		acc = x.call(f, {acc, x.elem(v[i])});
		if (collect)
			trail->push_back(acc);
	}
	return acc;
}
static Value stat(XCtx &x, int what) { // 0 median 1 variance 2 stddev
	x.argc(0, 0);
	auto n = numbers(x);
	if (n.empty())
		x.fail<EmptyContainerError>(x.recv() + " on an empty " + typeName(x.self.type));
	if (what == 0) {
		vector<size_t> idx(n.size());
		std::iota(idx.begin(), idx.end(), 0);
		std::stable_sort(idx.begin(), idx.end(), [&](size_t p, size_t q) { return n[p] < n[q]; });
		size_t h = n.size() / 2;
		if (n.size() % 2)
			return x.seq()[idx[h]];
		return Value::Float((n[idx[h - 1]] + n[idx[h]]) / 2);
	}
	double mean = 0, var = 0;
	for (double d : n) mean += d;
	mean /= (double)n.size();
	for (double d : n) var += (d - mean) * (d - mean);
	var /= (double)n.size();
	return Value::Float(what == 1 ? var : std::sqrt(var));
}
static Value sortedCopy(XCtx &x, const Value *f, bool reverse) {
	auto v = x.seq();
	vector<Value> keys;
	if (f)
		for (auto &e : v) keys.push_back(x.call(*f, {e}));
	vector<size_t> idx(v.size());
	std::iota(idx.begin(), idx.end(), 0);
	auto less = [&](size_t p, size_t q) { return f ? x.less(keys[p], keys[q]) : x.less(v[p], v[q]); };
	if (reverse)
		stableSort(idx, [&](size_t p, size_t q) { return less(q, p); }); // descending and stable: equal elements keep their order
	else
		stableSort(idx, less);
	vector<Value> out;
	out.reserve(idx.size());
	for (size_t i : idx) out.push_back(v[i]);
	return x.same(out);
}

static XTable seqCommon() {
	return {
		{"first", XF(return firstOrLast(x, true);)},
		{"last", XF(return firstOrLast(x, false);)},
		{"take", XF(x.argc(1, 1); long long n = x.intArg(0, "n"); if (n < 0) x.fail<ValueError>(x.recv() + " needs n >= 0, got " + std::to_string(n));
			auto &s = x.seq(); return x.same(vector<Value>(s.begin(), s.begin() + std::min<size_t>(n, s.size())));)},
		{"drop", XF(x.argc(1, 1); long long n = x.intArg(0, "n"); if (n < 0) x.fail<ValueError>(x.recv() + " needs n >= 0, got " + std::to_string(n));
			auto &s = x.seq(); return x.same(vector<Value>(s.begin() + std::min<size_t>(n, s.size()), s.end()));)},
		{"take_while", XF(x.argc(1, 1); Value f = x.fnArg(0); vector<Value> out;
			for (auto &e : vector<Value>(x.seq())) { if (!x.test(f, e)) break; out.push_back(e); } return x.same(out);)},
		{"drop_while", XF(x.argc(1, 1); Value f = x.fnArg(0); vector<Value> out; bool dropping = true;
			for (auto &e : vector<Value>(x.seq())) { if (dropping && x.test(f, e)) continue; dropping = false; out.push_back(e); } return x.same(out);)},
		{"windows", XF(x.argc(1, 1); long long n = x.intArg(0, "n"); if (n <= 0) x.fail<ValueError>(x.recv() + " needs n > 0, got " + std::to_string(n));
			auto &s = x.seq(); vector<Value> out;
			for (size_t i = 0; i + n <= s.size(); i++) out.push_back(x.same(vector<Value>(s.begin() + i, s.begin() + i + n)));
			return x.same(out);)},
		{"zip", XF(x.argc(1, 64); vector<vector<Value>> others; size_t n = x.seq().size();
			for (size_t i = 0; i < x.a.size(); i++) { others.push_back(x.iter(i, "other")); n = std::min(n, others.back().size()); }
			vector<Value> out;
			for (size_t i = 0; i < n; i++) { Value first = x.seq()[i]; if (first.type == ValueType::INSTANCE && (x.constView || x.self.isConst || first.isConst)) first.frozen = true; vector<Value> row{first}; for (auto &o : others) row.push_back(o[i]); out.push_back(Value::Tuple(row)); }
			return x.same(out);)},
		{"enumerate", XF(x.argc(0, 1); long long start = x.a.empty() ? 0 : x.intArg(0, "start"); vector<Value> out; long long i = start;
			for (auto &e : x.seq()) { Value el = e; if (el.type == ValueType::INSTANCE && (x.constView || x.self.isConst || el.isConst)) el.frozen = true; out.push_back(Value::Tuple({Value::Int(i++), el})); } return x.same(out);)},
		{"min_by", XF(return pickBy(x, false);)},
		{"max_by", XF(return pickBy(x, true);)},
		{"sum_by", XF(x.argc(1, 1); Value f = x.fnArg(0);
			auto *fo = f.type == ValueType::FUNCTION ? static_cast<FunctionObject *>(f.ref.get()) : nullptr;
			Value acc = !x.seq().empty() ? numSeed(0) : fo && fo->returnSpec ? zeroOf(fo->returnSpec, 0) : fo && fo->returnType == ValueType::FLOAT ? Value::Float(0.0) : Value::Int(0);
			for (auto &e : vector<Value>(x.seq())) { Value k = x.call(f, {e}); if (!isNumEl(k)) x.fail<TypeError>(x.recv() + " needs the function to return numbers, got " + tn(k)); acc = numAdd(acc, k); }
			return acc;)},
		{"product", XF(x.argc(0, 0); Value acc = seqStart(x.self, 1);
			for (auto &e : x.seq()) { if (!isNumEl(e)) x.fail<TypeError>(x.recv() + " needs numeric elements, got " + tn(e)); acc = numMul(acc, e); }
			return acc;)},
		{"group_by", XF(x.argc(1, 1); Value f = x.fnArg(0); ValueMap out;
			for (auto &e : vector<Value>(x.seq())) { Value k = x.call(f, {e}); auto it = out.find(k);
				if (it == out.end()) dictSlot(out, k) = Value::List({e}); else static_cast<ListObject *>(it->second.ref.get())->elements.push_back(e); }
			return Value::Dict(out);)},
		{"count_by", XF(x.argc(1, 1); Value f = x.fnArg(0); ValueMap out;
			for (auto &e : vector<Value>(x.seq())) { Value k = x.call(f, {e}); auto it = out.find(k); if (it == out.end()) dictSlot(out, k) = Value::Int(1); else it->second.iVal++; }
			return Value::Dict(out);)},
		{"find_index", XF(x.argc(1, 1); Value f = x.fnArg(0); long long i = 0;
			for (auto &e : vector<Value>(x.seq())) { if (x.test(f, e)) return Value::Int(i); i++; } return Value::Int(-1);)},
		{"find_last", XF(x.argc(1, 1); Value f = x.fnArg(0); auto v = x.seq();
			for (size_t i = v.size(); i-- > 0;) if (x.test(f, v[i])) return v[i]; return Value::None();)},
		{"any", XF(return quantifier(x, 0);)},
		{"all", XF(return quantifier(x, 1);)},
		{"none", XF(return quantifier(x, 2);)},
		{"reduce", XF(x.argc(1, 2); Value f = x.fnArg(0); auto &s = x.seq();
			if (x.a.size() == 2) return fold(x, x.a[1], f, 0, false, nullptr);
			if (s.empty()) x.fail<EmptyContainerError>(x.recv() + " with no initial value on an empty " + typeName(x.self.type));
			return fold(x, s[0], f, 1, false, nullptr);)},
		{"fold", XF(x.argc(2, 2); Value f = x.fnArg(1); return fold(x, x.a[0], f, 0, false, nullptr);)},
		{"scan", XF(x.argc(2, 2); Value f = x.fnArg(0); vector<Value> out; fold(x, x.a[1], f, 0, true, &out); return x.same(out);)},
		{"filter", XF(x.argc(1, 1); Value f = x.fnArg(0); vector<Value> out;
			for (auto &e : vector<Value>(x.seq())) if (x.test(f, e)) out.push_back(e); return x.same(out);)},
		{"each", XF(x.argc(1, 1); Value f = x.fnArg(0); for (auto &e : vector<Value>(x.seq())) x.call(f, {e}); return x.self;)},
		{"flat_map", XF(x.argc(1, 1); Value f = x.fnArg(0); vector<Value> out;
			for (auto &e : vector<Value>(x.seq())) { Value r = x.call(f, {e}); ValueType t = r.type;
				if (t == ValueType::LIST || t == ValueType::TUPLE || t == ValueType::SET) { x.a.push_back(r); auto part = x.iter(x.a.size() - 1, "result"); x.a.pop_back(); out.insert(out.end(), part.begin(), part.end()); }
				else out.push_back(r); }
			return x.same(out);)},
		{"contains", XF(x.argc(1, 1); for (auto &e : x.seq()) if (e.strictEquals(x.a[0])) return Value::Bool(true); return Value::Bool(false);)},
		{"contains_all", XF(x.argc(1, 1); for (auto &n : x.iter(0, "items")) { bool f = false; for (auto &e : x.seq()) if (e.strictEquals(n)) { f = true; break; } if (!f) return Value::Bool(false); } return Value::Bool(true);)},
		{"contains_any", XF(x.argc(1, 1); for (auto &n : x.iter(0, "items")) for (auto &e : x.seq()) if (e.strictEquals(n)) return Value::Bool(true); return Value::Bool(false);)},
		{"is_empty", XF(x.argc(0, 0); return Value::Bool(x.seq().empty());)},
		{"to_list", XF(x.argc(0, 0); return Value::List(x.seq());)},
		{"copy", XF(x.argc(0, 0); return x.same(x.seq());)},
		{"to_tuple", XF(x.argc(0, 0); return Value::Tuple(x.seq());)},
		{"to_set", XF(x.argc(0, 0); ValueSet s(x.seq().begin(), x.seq().end()); return Value::Set(s);)},
		{"to_dict", XF(x.argc(0, 0); ValueMap out;
			for (auto &e : x.seq()) {
				if ((e.type != ValueType::LIST && e.type != ValueType::TUPLE)) x.fail<TypeError>(x.recv() + " needs a sequence of pairs, got an element of type " + tn(e));
				auto &p = e.type == ValueType::LIST ? (const std::vector<Value> &)static_cast<ListObject *>(e.ref.get())->elements : static_cast<TupleObject *>(e.ref.get())->elements;
				if (p.size() != 2) x.fail<ValueError>(x.recv() + " needs pairs of 2 elements, got one with " + std::to_string(p.size()));
				out[p[0]] = p[1]; }
			return Value::Dict(out);)},
		{"index_of_all", XF(x.argc(1, 1); vector<Value> out; auto &s = x.seq(); for (size_t i = 0; i < s.size(); i++) if (s[i].strictEquals(x.a[0])) out.push_back(Value::Int((long long)i)); return Value::List(out);)},
		{"is_sorted", XF(x.argc(0, 0); auto &s = x.seq(); for (size_t i = 1; i < s.size(); i++) if (x.less(s[i], s[i - 1])) return Value::Bool(false); return Value::Bool(true);)},
		{"binary_search", XF(x.argc(1, 1); auto &s = x.seq(); size_t lo = 0, hi = s.size();
			while (lo < hi) { size_t mid = (lo + hi) / 2; if (x.less(s[mid], x.a[0])) lo = mid + 1; else hi = mid; }
			return Value::Int(lo < s.size() && s[lo].strictEquals(x.a[0]) ? (long long)lo : -1);)},
		{"median", XF(return stat(x, 0);)},
		{"variance", XF(return stat(x, 1);)},
		{"stddev", XF(return stat(x, 2);)},
		{"mode", XF(x.argc(0, 0); auto &s = x.seq(); if (s.empty()) x.fail<EmptyContainerError>(x.recv() + " on an empty " + typeName(x.self.type));
			std::unordered_map<Value, long long, ValueHash, ValueEqual> cnt; for (auto &e : s) cnt[e]++;
			size_t best = 0; long long bc = 0; for (size_t i = 0; i < s.size(); i++) if (cnt[s[i]] > bc) { bc = cnt[s[i]]; best = i; }
			return s[best];)},
		{"cumsum", XF(x.argc(0, 0); vector<Value> out; Value acc = numSeed(0);
			for (auto &e : x.seq()) { if (!isNumEl(e)) x.fail<TypeError>(x.recv() + " needs numeric elements, got " + tn(e)); acc = numAdd(acc, e); out.push_back(acc); }
			return x.same(out);)},
		{"diff", XF(x.argc(0, 0); vector<Value> out; auto &s = x.seq();
			for (size_t i = 0; i < s.size(); i++) { if (!isNumEl(s[i])) x.fail<TypeError>(x.recv() + " needs numeric elements, got " + tn(s[i])); if (i) out.push_back(numSub(s[i], s[i - 1])); }
			return x.same(out);)},
		{"minmax", XF(x.argc(0, 0); auto &s = x.seq(); if (s.empty()) x.fail<EmptyContainerError>(x.recv() + " on an empty " + typeName(x.self.type));
			Value lo = s[0], hi = s[0]; for (auto &e : s) { if (x.less(e, lo)) lo = e; if (x.less(hi, e)) hi = e; } return Value::Tuple({lo, hi});)},
		{"starts_with", XF(x.argc(1, 1); auto p = x.iter(0, "prefix"); auto &s = x.seq(); if (p.size() > s.size()) return Value::Bool(false);
			for (size_t i = 0; i < p.size(); i++) if (!s[i].strictEquals(p[i])) return Value::Bool(false); return Value::Bool(true);)},
		{"ends_with", XF(x.argc(1, 1); auto p = x.iter(0, "suffix"); auto &s = x.seq(); if (p.size() > s.size()) return Value::Bool(false);
			for (size_t i = 0; i < p.size(); i++) if (!s[s.size() - p.size() + i].strictEquals(p[i])) return Value::Bool(false); return Value::Bool(true);)},
		{"pairs", XF(x.argc(0, 0); auto &s = x.seq(); vector<Value> out; for (size_t i = 0; i + 1 < s.size(); i++) out.push_back(Value::Tuple({s[i], s[i + 1]})); return x.same(out);)},
		{"transpose", XF(x.argc(0, 0); auto &s = x.seq(); vector<vector<Value>> rows; size_t w = 0;
			for (size_t i = 0; i < s.size(); i++) { if (s[i].type != ValueType::LIST && s[i].type != ValueType::TUPLE) x.fail<TypeError>(x.recv() + " needs a sequence of lists, got an element of type " + tn(s[i]));
				x.a.push_back(s[i]); rows.push_back(x.iter(x.a.size() - 1, "row")); x.a.pop_back(); if (i && rows[i].size() != w) x.fail<ValueError>(x.recv() + " needs rows of equal length, got " + std::to_string(w) + " and " + std::to_string(rows[i].size())); w = rows[i].size(); }
			vector<Value> out; for (size_t c = 0; c < w; c++) { vector<Value> col; col.reserve(rows.size());
			for (auto &r : rows) col.push_back(r[c]); out.push_back(Value::List(col)); }
			return x.same(out);)},
		{"sorted", XF(x.argc(0, 1); bool rev = x.a.empty() ? false : x.a[0].asBool(); return sortedCopy(x, nullptr, rev);)},
		{"sorted_by", XF(x.argc(1, 2); Value f = x.fnArg(0); bool rev = x.a.size() > 1 ? x.a[1].asBool() : false; return sortedCopy(x, &f, rev);)},
		{"reversed", XF(x.argc(0, 0); vector<Value> v(x.seq().rbegin(), x.seq().rend()); return x.same(v);)},
	};
}

const XTable &extTupleTable() {
	static const XTable t = [] {
		XTable table = seqCommon();
		table["reverse"] = XF(x.argc(0, 0); vector<Value> v(x.seq().rbegin(), x.seq().rend()); return Value::Tuple(v);); // tuples are immutable: a new tuple
		return table;
	}();
	return t;
}

static long long normIndex(XCtx &x, size_t i, const char *what, size_t n) {
	long long k = x.intArg(i, what);
	if (k < 0)
		k += (long long)n;
	if (k < 0 || k >= (long long)n)
		x.fail<IndexError>(x.recv() + " " + what + " " + std::to_string(x.a[i].iVal) + " is out of range for a list of " + std::to_string(n));
	return k;
}
const XTable &extListTable() {
	static const XTable t = [] {
		XTable table = seqCommon();
		table["compact"] = XF(x.mut(); x.argc(0, 0); vector<Value> out; for (auto &e : x.elems()) if (e.type != ValueType::NONE) out.push_back(e); x.elems() = out; return x.self;);
		table["dedup"] = XF(x.mut(); x.argc(0, 0); vector<Value> out; for (auto &e : x.elems()) if (out.empty() || !out.back().strictEquals(e)) out.push_back(e); x.elems() = out; return x.self;);
		table["intersperse"] = XF(x.mut(); x.argc(1, 1); x.checkWrite(x.a[0]); vector<Value> out; auto &s = x.elems();
			for (size_t i = 0; i < s.size(); i++) { if (i) out.push_back(x.a[0]); out.push_back(s[i]); } x.elems() = out; return x.self;);
		table["interleave"] = XF(x.mut(); x.argc(1, 1); auto o = x.iter(0, "other"); vector<Value> out; auto &s = x.elems();
			for (size_t i = 0; i < std::max(s.size(), o.size()); i++) { if (i < s.size()) out.push_back(s[i]); if (i < o.size()) { x.checkWrite(o[i]); out.push_back(o[i]); } }
			x.elems() = out; return x.self;);
		table["swap"] = XF(x.mut(); x.argc(2, 2); auto &s = x.elems(); long long i = normIndex(x, 0, "index", s.size()), j = normIndex(x, 1, "index", s.size()); std::swap(s[i], s[j]); return x.self;);
		table["insert_sorted"] = XF(x.mut(); x.argc(1, 1); x.checkWrite(x.a[0]); auto &s = x.elems(); size_t lo = 0, hi = s.size();
			while (lo < hi) { size_t mid = (lo + hi) / 2; if (x.less(x.a[0], s[mid])) hi = mid; else lo = mid + 1; }
			s.insert(s.begin() + lo, x.a[0]); return x.self;);
		table["remove_all"] = XF(x.mut(); x.argc(1, 1); vector<Value> out; for (auto &e : x.elems()) if (!e.strictEquals(x.a[0])) out.push_back(e); x.elems() = out; return x.self;);
		table["remove_if"] = XF(x.mut(); x.argc(1, 1); Value f = x.fnArg(0); vector<Value> out; for (auto &e : vector<Value>(x.elems())) if (!x.test(f, e)) out.push_back(e); x.elems() = out; return x.self;);
		table["retain"] = XF(x.mut(); x.argc(1, 1); Value f = x.fnArg(0); vector<Value> out; for (auto &e : vector<Value>(x.elems())) if (x.test(f, e)) out.push_back(e); x.elems() = out; return x.self;);
		table["repeat"] = XF(x.mut(); x.argc(1, 1); long long n = x.intArg(0, "n"); if (n < 0) x.fail<ValueError>(x.recv() + " needs n >= 0, got " + std::to_string(n));
			x.sizeCap(n, x.elems().size()); vector<Value> out; for (long long i = 0; !x.elems().empty() && i < n; i++) for (auto &e : x.elems()) out.push_back(deepCopy(e)); x.elems() = out; return x.self;);
		table["sort_by"] = XF(x.mut(); x.argc(1, 2); Value f = x.fnArg(0); bool rev = x.a.size() > 1 ? x.a[1].asBool() : false;
			Value r = sortedCopy(x, &f, rev); x.elems() = static_cast<ListObject *>(r.ref.get())->elements; return x.self;);
		return table;
	}();
	return t;
}
