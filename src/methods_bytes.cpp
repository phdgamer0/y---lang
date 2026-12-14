// The `bytes` type: a mutable array of uint8, one byte per element (see docs/bytes-type.md).
// Elements read as `byte` (uint8); a store takes an int 0..255 or an integer fixed-width value that fits, else OverflowError / TypeError.
#include "methods_ext.hpp"
#include "ylang/fixed.hpp"

static string tn(const Value &v) { return v.type == ValueType::BIGINT ? string("a big int") : string(typeName(v.type)) + "()"; }
using Bytes = std::vector<uint8_t>;

uint8_t bytesElemOf(const Value &v) {
	y_i128 n;
	if (v.type == ValueType::INT)
		n = v.iVal;
	else if (v.type == ValueType::FIXED && !fwIsFloat(fwKind(v)))
		n = fixedInt(v);
	else if (v.type == ValueType::BIGINT) {
		if (!bigToI128(v, n))
			n = (y_i128)1 << 100;
	} else
		throw TypeError("a bytes element must be an int from 0 to 255, got " + (v.type == ValueType::FIXED ? string(fwName(fwKind(v))) + "()" : tn(v)), 0, 0);
	if (!fwFits(FW_U8, n))
		throw OverflowError(fwCtorOverflowMsg(FW_U8, v.type == ValueType::BIGINT ? "a big int" : fwI128ToString(n)), 0, 0);
	return (uint8_t)n;
}
bool bytesHas(const Value &b, const Value &x) {
	if (x.type == ValueType::BYTES)
		return std::search(bytesOf(b).begin(), bytesOf(b).end(), bytesOf(x).begin(), bytesOf(x).end()) != bytesOf(b).end();
	y_i128 n;
	if (x.type == ValueType::INT)
		n = x.iVal;
	else if (x.type == ValueType::FIXED && !fwIsFloat(fwKind(x)))
		n = fixedInt(x);
	else
		return false;
	return n >= 0 && n <= 255 && std::find(bytesOf(b).begin(), bytesOf(b).end(), (uint8_t)n) != bytesOf(b).end();
}

// the elements of any iterable (list, tuple, set, range, vector, bytes) as bytes; the whole source is checked before anything is returned
Bytes bytesFromIterable(const Value &src) {
	if (src.type == ValueType::BYTES)
		return bytesOf(src);
	vector<Value> vals;
	if (src.type == ValueType::STRING || !iterToVec(src, vals))
		throw TypeError("expected a list, tuple, range or bytes of ints 0..255, got " + tn(src), 0, 0);
	Bytes out;
	out.reserve(vals.size());
	for (const auto &e : vals)
		out.push_back(bytesElemOf(e));
	return out;
}

Value bytesConstruct(const vector<Value> &args, int l, int c) {
	if (args.size() > 1)
		throw TooManyArgumentsError("bytes() takes 0 or 1 arguments, got " + std::to_string(args.size()), l, c);
	if (args.empty())
		return Value::Bytes();
	Value a = args[0];
	while (a.type == ValueType::REFERENCE && a.get_ptr_safe())
		a = *a.get_ptr_safe();
	try {
		if (a.type == ValueType::STRING)
			return Value::Bytes(Bytes(a.asString().begin(), a.asString().end()));
		if (a.type == ValueType::INT || (a.type == ValueType::FIXED && !fwIsFloat(fwKind(a)))) {
			long long n = a.type == ValueType::INT ? a.iVal : (long long)fixedInt(a);
			if (n < 0)
				throw ValueError("bytes() size cannot be negative, got " + std::to_string(n), l, c);
			if (n > 500000000LL)
				throw MemoryError("bytes(" + std::to_string(n) + ") is too large", l, c);
			return Value::Bytes(Bytes((size_t)n, 0));
		}
		return Value::Bytes(bytesFromIterable(a));
	} catch (LangError &e) {
		if (e.line == 0)
			e.line = l, e.col = c;
		throw;
	}
}

// ---------------- methods ----------------
#define XF(...) [](XCtx &x) -> Value { __VA_ARGS__ }
static Bytes &D(XCtx &x) { return bytesOf(x.self); }
// a store element, with the call's position on its error
static uint8_t elemAt(XCtx &x, const Value &v) {
	try {
		return bytesElemOf(v);
	} catch (LangError &e) {
		if (e.line == 0)
			e.line = x.m->line, e.col = x.m->col;
		throw;
	}
}
// the needle of find / index / count / remove: one byte, or (find / index / count) a bytes
static Bytes needle(XCtx &x, bool allowBytes) {
	if (x.a[0].type == ValueType::BYTES && allowBytes)
		return bytesOf(x.a[0]);
	return Bytes{elemAt(x, x.a[0])};
}
static long long findAt(const Bytes &h, const Bytes &n, size_t from = 0) {
	if (from > h.size())
		return -1;
	auto it = std::search(h.begin() + from, h.end(), n.begin(), n.end());
	return it == h.end() && !n.empty() ? -1 : (long long)(it - h.begin());
}

const XTable &extBytesTable() {
	static XTable t;
	if (!t.empty())
		return t;
	t["append"] = XF(x.mut(); x.argc(1, 1); D(x).push_back(elemAt(x, x.a[0])); return x.self;);
	t["extend"] = XF(x.mut(); x.argc(1, 1); Bytes more; try { more = bytesFromIterable(x.a[0]); } catch (LangError &e) { if (e.line == 0) e.line = x.m->line, e.col = x.m->col; throw; } D(x).insert(D(x).end(), more.begin(), more.end()); return x.self;);
	t["insert"] = XF(x.mut(); x.argc(2, 2); auto &d = D(x); long long i = x.intArg(0, "index"); if (i < 0) i += (long long)d.size(); if (i < 0 || i > (long long)d.size()) x.fail<IndexError>("Index out of bounds"); d.insert(d.begin() + i, elemAt(x, x.a[1])); return x.self;);
	t["pop"] = XF(x.mut(); x.argc(0, 1); auto &d = D(x); if (d.empty()) x.fail<EmptyContainerError>("pop from empty bytes"); long long i = (long long)d.size() - 1; if (!x.a.empty()) { i = x.intArg(0, "index"); if (i < 0) i += (long long)d.size(); if (i < 0 || i >= (long long)d.size()) x.fail<IndexError>("pop index out of bounds"); } uint8_t b = d[i]; d.erase(d.begin() + i); return Value::Fixed(FW_U8, b););
	t["remove"] = XF(x.mut(); x.argc(1, 1); auto &d = D(x); Bytes n = needle(x, false); auto it = std::find(d.begin(), d.end(), n[0]); if (it == d.end()) x.fail<ValueError>("bytes.remove(x): x not in bytes"); d.erase(it); return x.self;);
	t["clear"] = XF(x.mut(); x.argc(0, 0); D(x).clear(); return x.self;);
	t["find"] = XF(x.argc(1, 1); return Value::Int(findAt(D(x), needle(x, true))););
	t["index"] = t["find"]; // like list.index: -1 when it is not there
	t["count"] = XF(x.argc(1, 1); auto &d = D(x); Bytes n = needle(x, true); if (n.empty()) return Value::Int((long long)d.size() + 1); long long cnt = 0, at = 0; while ((at = findAt(d, n, (size_t)at)) >= 0) { cnt++; at += (long long)n.size(); } return Value::Int(cnt););
	t["reverse"] = XF(x.argc(0, 1); bool mod = true; if (!x.a.empty()) { if (x.a[0].type != ValueType::BOOL) x.fail<TypeError>("bytes.reverse() needs a bool for 'modify_original', got " + tn(x.a[0])); mod = x.a[0].asBool(); } if (mod) { x.mut(); std::reverse(D(x).begin(), D(x).end()); return x.self; } Bytes r(D(x).rbegin(), D(x).rend()); return Value::Bytes(std::move(r)););
	t["sort"] = XF(x.argc(0, 2); bool rev = false, mod = true; if (x.a.size() > 0) { if (x.a[0].type != ValueType::BOOL) x.fail<TypeError>("bytes.sort() needs a bool for 'reverse_sort', got " + tn(x.a[0])); rev = x.a[0].asBool(); } if (x.a.size() > 1) { if (x.a[1].type != ValueType::BOOL) x.fail<TypeError>("bytes.sort() needs a bool for 'modify_original', got " + tn(x.a[1])); mod = x.a[1].asBool(); } Bytes r = D(x); std::sort(r.begin(), r.end()); if (rev) std::reverse(r.begin(), r.end()); if (mod) { x.mut(); D(x) = std::move(r); return x.self; } return Value::Bytes(std::move(r)););
	t["hex"] = XF(x.argc(0, 0); return Value::String(bytesHex(D(x))););
	t["to_str"] = XF(x.argc(0, 0); long long bad = bytesBadUtf8(D(x)); if (bad >= 0) x.fail<ValueError>("bytes.to_str(): invalid UTF-8 at byte " + std::to_string(bad)); return Value::String(string(D(x).begin(), D(x).end())););
	t["decode"] = t["to_str"];
	return t;
}
