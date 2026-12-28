// Hand-written C++17 version of apps/calc/src/main.ymm: same recursive-descent parser over byte tokens, same value model
// (int64 | bigint | double, results normalised so a bigint never fits an int64), same messages.
// Differs: the bigint is an own small one (base 2^32, schoolbook multiplication, Knuth division, repeated division by 10^9 to print)
// instead of the runtime's; the call-depth limit of the VM ("Maximum recursion depth exceeded (20000 nested calls)") is imitated by a
// counter in the five parser functions calibrated on the VM (parentheses: 3998 deep pass, 3999 fail); an uncaught error prints
// "error: Class: message" and exits 1 (the VM prints its full diagnostic).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <vector>

struct Err { std::string cls, msg; };
struct CalcError { std::string msg; int64_t pos; };

// ---------------------------------------------------------------- bigint
struct Big {
	bool neg = false;
	std::vector<uint32_t> m; // little endian, no leading zeros, empty = 0
	void trim() { while (!m.empty() && !m.back()) m.pop_back(); if (m.empty()) neg = false; }
	static Big from(int64_t v) {
		Big b;
		uint64_t u = v < 0 ? 0 - (uint64_t)v : (uint64_t)v;
		b.neg = v < 0;
		while (u) { b.m.push_back((uint32_t)u); u >>= 32; }
		return b;
	}
	bool fits() const {
		if (m.size() > 2) return false;
		uint64_t u = 0;
		for (size_t i = m.size(); i-- > 0;) u = (u << 32) | m[i];
		return neg ? u <= (1ull << 63) : u < (1ull << 63);
	}
	int64_t toInt() const {
		uint64_t u = 0;
		for (size_t i = m.size(); i-- > 0;) u = (u << 32) | m[i];
		return neg ? (int64_t)(0 - u) : (int64_t)u;
	}
	size_t bits() const { return m.empty() ? 0 : m.size() * 32 - __builtin_clz(m.back()); }
};
static int cmpMag(const std::vector<uint32_t> &a, const std::vector<uint32_t> &b) {
	if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
	for (size_t i = a.size(); i-- > 0;) if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
	return 0;
}
static std::vector<uint32_t> addMag(const std::vector<uint32_t> &a, const std::vector<uint32_t> &b) {
	const auto &x = a.size() >= b.size() ? a : b; const auto &y = a.size() >= b.size() ? b : a;
	std::vector<uint32_t> r(x.size() + 1);
	uint64_t c = 0;
	for (size_t i = 0; i < x.size(); i++) { c += (uint64_t)x[i] + (i < y.size() ? y[i] : 0); r[i] = (uint32_t)c; c >>= 32; }
	r[x.size()] = (uint32_t)c;
	return r;
}
static std::vector<uint32_t> subMag(const std::vector<uint32_t> &a, const std::vector<uint32_t> &b) { // a >= b
	std::vector<uint32_t> r(a.size());
	int64_t br = 0;
	for (size_t i = 0; i < a.size(); i++) {
		int64_t d = (int64_t)a[i] - (i < b.size() ? b[i] : 0) - br;
		br = d < 0; r[i] = (uint32_t)(d + (br ? (1ll << 32) : 0));
	}
	return r;
}
static Big bigAdd(const Big &a, const Big &b) {
	Big r;
	if (a.neg == b.neg) { r.m = addMag(a.m, b.m); r.neg = a.neg; }
	else {
		int c = cmpMag(a.m, b.m);
		if (c == 0) return r;
		if (c > 0) { r.m = subMag(a.m, b.m); r.neg = a.neg; } else { r.m = subMag(b.m, a.m); r.neg = b.neg; }
	}
	r.trim();
	return r;
}
static Big bigNeg(Big a) { if (!a.m.empty()) a.neg = !a.neg; return a; }
static Big bigMul(const Big &a, const Big &b) {
	Big r;
	if (a.m.empty() || b.m.empty()) return r;
	r.m.assign(a.m.size() + b.m.size(), 0);
	for (size_t i = 0; i < a.m.size(); i++) {
		uint64_t c = 0, x = a.m[i];
		for (size_t j = 0; j < b.m.size(); j++) { c += x * b.m[j] + r.m[i + j]; r.m[i + j] = (uint32_t)c; c >>= 32; }
		r.m[i + b.m.size()] = (uint32_t)c;
	}
	r.neg = a.neg != b.neg;
	r.trim();
	return r;
}
// magnitude division: q = a / b, r = a % b (b != 0)
static void divMag(const std::vector<uint32_t> &a, const std::vector<uint32_t> &b, std::vector<uint32_t> &q, std::vector<uint32_t> &r) {
	if (cmpMag(a, b) < 0) { q.clear(); r = a; return; }
	if (b.size() == 1) {
		q.assign(a.size(), 0);
		uint64_t rem = 0;
		for (size_t i = a.size(); i-- > 0;) { rem = (rem << 32) | a[i]; q[i] = (uint32_t)(rem / b[0]); rem %= b[0]; }
		r.clear(); if (rem) r.push_back((uint32_t)rem);
		while (!q.empty() && !q.back()) q.pop_back();
		return;
	}
	int s = __builtin_clz(b.back());
	size_t n = b.size(), mm = a.size() - n;
	std::vector<uint32_t> v(n), u(a.size() + 1);
	for (size_t i = n; i-- > 0;) v[i] = (b[i] << s) | (s && i ? (uint32_t)((uint64_t)b[i - 1] >> (32 - s)) : 0);
	u[a.size()] = s ? (uint32_t)((uint64_t)a.back() >> (32 - s)) : 0;
	for (size_t i = a.size(); i-- > 0;) u[i] = (a[i] << s) | (s && i ? (uint32_t)((uint64_t)a[i - 1] >> (32 - s)) : 0);
	q.assign(mm + 1, 0);
	for (size_t j = mm + 1; j-- > 0;) {
		uint64_t num = ((uint64_t)u[j + n] << 32) | u[j + n - 1];
		uint64_t qh = num / v[n - 1], rh = num % v[n - 1];
		while (qh >= (1ull << 32) || qh * v[n - 2] > ((rh << 32) | u[j + n - 2])) { qh--; rh += v[n - 1]; if (rh >= (1ull << 32)) break; }
		int64_t borrow = 0; uint64_t carry = 0;
		for (size_t i = 0; i < n; i++) {
			uint64_t p = qh * v[i] + carry; carry = p >> 32;
			int64_t t = (int64_t)u[i + j] - borrow - (int64_t)(uint32_t)p;
			u[i + j] = (uint32_t)t; borrow = t < 0;
		}
		int64_t t = (int64_t)u[j + n] - borrow - (int64_t)carry;
		u[j + n] = (uint32_t)t;
		if (t < 0) {
			qh--; uint64_t c = 0;
			for (size_t i = 0; i < n; i++) { c += (uint64_t)u[i + j] + v[i]; u[i + j] = (uint32_t)c; c >>= 32; }
			u[j + n] += (uint32_t)c;
		}
		q[j] = (uint32_t)qh;
	}
	r.assign(n, 0);
	for (size_t i = 0; i < n; i++) r[i] = (u[i] >> s) | (s ? (uint32_t)((uint64_t)u[i + 1] << (32 - s)) : 0);
	while (!q.empty() && !q.back()) q.pop_back();
	while (!r.empty() && !r.back()) r.pop_back();
}
// floor division and modulo (sign of the divisor)
static void bigDivMod(const Big &a, const Big &b, Big &q, Big &r) {
	divMag(a.m, b.m, q.m, r.m);
	q.neg = a.neg != b.neg; r.neg = a.neg;
	q.trim(); r.trim();
	if (!r.m.empty() && a.neg != b.neg) {
		q = bigAdd(q, Big::from(-1));
		r = bigAdd(r, b);
	}
}
static std::string bigStr(const Big &a) {
	if (a.m.empty()) return "0";
	std::vector<uint32_t> t = a.m;
	std::string out;
	while (!t.empty()) {
		uint64_t rem = 0;
		for (size_t i = t.size(); i-- > 0;) { rem = (rem << 32) | t[i]; t[i] = (uint32_t)(rem / 1000000000u); rem %= 1000000000u; }
		while (!t.empty() && !t.back()) t.pop_back();
		for (int k = 0; k < 9 && (rem || !t.empty()); k++) { out.push_back('0' + rem % 10); rem /= 10; }
	}
	if (a.neg) out.push_back('-');
	std::reverse(out.begin(), out.end());
	return out;
}
static Big bigFromDigits(const std::string &s) {
	Big r;
	for (size_t i = 0; i < s.size(); i += 9) {
		size_t n = std::min<size_t>(9, s.size() - i);
		uint64_t chunk = std::stoull(s.substr(i, n)), mul = 1;
		for (size_t k = 0; k < n; k++) mul *= 10;
		uint64_t c = chunk;
		for (auto &w : r.m) { c += (uint64_t)w * mul; w = (uint32_t)c; c >>= 32; }
		if (c) r.m.push_back((uint32_t)c);
	}
	r.trim();
	return r;
}
static double bigToDouble(const Big &a) { // correctly rounded, saturating to +-inf
	size_t L = a.bits();
	double d;
	if (L > 1024) d = INFINITY;
	else if (L <= 64) { uint64_t u = 0; for (size_t i = a.m.size(); i-- > 0;) u = (u << 32) | a.m[i]; d = (double)u; }
	else {
		size_t sh = L - 64; uint64_t top = 0; bool sticky = false;
		for (size_t bit = sh; bit < L; bit++) top |= (uint64_t)((a.m[bit / 32] >> (bit % 32)) & 1) << (bit - sh);
		for (size_t i = 0; i < sh / 32 && !sticky; i++) sticky = a.m[i] != 0;
		if (!sticky && sh % 32) sticky = (a.m[sh / 32] & ((1u << (sh % 32)) - 1)) != 0;
		if (sticky) top |= 1;
		d = std::ldexp((double)top, (int)sh);
	}
	return a.neg ? -d : d;
}
static double bigTrueDiv(const Big &a, const Big &b) { // correctly rounded a / b (b != 0)
	if (a.m.empty()) return 0.0;
	int64_t sh = (int64_t)b.bits() + 66 - (int64_t)a.bits();
	if (sh < 0) sh = 0;
	Big x = a; x.neg = false;
	size_t ws = sh / 32, bs = sh % 32;
	if (bs) { uint32_t c = 0; for (auto &w : x.m) { uint32_t nw = (w << bs) | c; c = w >> (32 - bs); w = nw; } if (c) x.m.push_back(c); }
	x.m.insert(x.m.begin(), ws, 0);
	Big y = b, q, r; y.neg = false;
	divMag(x.m, y.m, q.m, r.m);
	if (!r.m.empty()) { if (q.m.empty()) q.m.push_back(0); q.m[0] |= 1; }
	double d = std::ldexp(bigToDouble(q), (int)-sh);
	return a.neg != b.neg ? -d : d;
}
static Big bigFromDouble(double d) { // d integral and finite
	Big r;
	bool neg = d < 0; d = std::fabs(d);
	int e; double f = std::frexp(d, &e);
	uint64_t mant = (uint64_t)std::ldexp(f, 53); e -= 53;
	if (e < 0) { mant >>= -e; e = 0; }
	while (mant) { r.m.push_back((uint32_t)mant); mant >>= 32; }
	size_t ws = e / 32, bs = e % 32;
	if (bs) { uint32_t c = 0; for (auto &w : r.m) { uint32_t nw = (w << bs) | c; c = w >> (32 - bs); w = nw; } if (c) r.m.push_back(c); }
	r.m.insert(r.m.begin(), ws, 0);
	r.neg = neg; r.trim();
	return r;
}

// ---------------------------------------------------------------- values
struct V {
	enum T { I, B, F } t = I;
	int64_t i = 0; double f = 0; Big b;
	static V Int(int64_t x) { V v; v.i = x; return v; }
	static V Flt(double x) { V v; v.t = F; v.f = x; return v; }
	static V Bg(Big x) { // normalise: a bigint never fits an int64
		V v;
		if (x.fits()) { v.i = x.toInt(); return v; }
		v.t = B; v.b = std::move(x); return v;
	}
};
static Big toBig(const V &v) { return v.t == V::I ? Big::from(v.i) : v.b; }
static double toD(const V &v) { return v.t == V::I ? (double)v.i : v.t == V::F ? v.f : bigToDouble(v.b); } // saturating
static double toFloatChecked(const V &v) { // float(v): OverflowError for a bigint beyond double
	if (v.t == V::B && std::isinf(bigToDouble(v.b))) throw Err{"OverflowError", "int too large to convert to float"};
	return toD(v);
}
static V fromDoubleInt(double d) { // result of // on floats
	if (std::isnan(d) || std::isinf(d)) throw Err{"ValueError", std::string("Floor division result is ") + (std::isnan(d) ? "nan" : d < 0 ? "-inf" : "inf") + ", which is not an int"};
	if (std::fabs(d) < 9.2e18) return V::Int((int64_t)d);
	return V::Bg(bigFromDouble(d));
}
static std::string fmtD(const char *f, double x) { char buf[64]; std::snprintf(buf, sizeof buf, f, x); return buf; }
static std::string show(const V &v) {
	if (v.t == V::F) {
		if (std::isnan(v.f)) return "nan";
		if (std::fabs(v.f) < 1e15 && v.f == std::floor(v.f)) return fmtD("%.1f", v.f);
		return fmtD("%.10g", v.f);
	}
	return v.t == V::I ? std::to_string(v.i) : bigStr(v.b);
}
static V vadd(const V &a, const V &b) {
	if (a.t == V::F || b.t == V::F) return V::Flt(toD(a) + toD(b));
	int64_t r;
	if (a.t == V::I && b.t == V::I && !__builtin_add_overflow(a.i, b.i, &r)) return V::Int(r);
	return V::Bg(bigAdd(toBig(a), toBig(b)));
}
static V vsub(const V &a, const V &b) {
	if (a.t == V::F || b.t == V::F) return V::Flt(toD(a) - toD(b));
	int64_t r;
	if (a.t == V::I && b.t == V::I && !__builtin_sub_overflow(a.i, b.i, &r)) return V::Int(r);
	return V::Bg(bigAdd(toBig(a), bigNeg(toBig(b))));
}
static V vmul(const V &a, const V &b) {
	if (a.t == V::F || b.t == V::F) return V::Flt(toD(a) * toD(b));
	int64_t r;
	if (a.t == V::I && b.t == V::I && !__builtin_mul_overflow(a.i, b.i, &r)) return V::Int(r);
	return V::Bg(bigMul(toBig(a), toBig(b)));
}
static V vneg(const V &a) {
	if (a.t == V::F) return V::Flt(-a.f);
	if (a.t == V::I && a.i != INT64_MIN) return V::Int(-a.i);
	return V::Bg(bigNeg(toBig(a)));
}
static V vfloordiv(const V &a, const V &b) { // b != 0
	if (a.t == V::F || b.t == V::F) return fromDoubleInt(std::floor(toD(a) / toD(b)));
	if (a.t == V::I && b.t == V::I && !(a.i == INT64_MIN && b.i == -1)) {
		int64_t q = a.i / b.i;
		if ((a.i % b.i) && ((a.i < 0) != (b.i < 0))) q--;
		return V::Int(q);
	}
	Big q, r; bigDivMod(toBig(a), toBig(b), q, r);
	return V::Bg(std::move(q));
}
static V vmod(const V &a, const V &b) {
	if (a.t == V::F || b.t == V::F) {
		double x = toD(a), y = toD(b), r = std::fmod(x, y);
		if (r != 0 && (r < 0) != (y < 0)) r += y;
		return V::Flt(r);
	}
	if (a.t == V::I && b.t == V::I) {
		if (b.i == -1) return V::Int(0);
		int64_t r = a.i % b.i;
		if (r && ((r < 0) != (b.i < 0))) r += b.i;
		return V::Int(r);
	}
	Big q, r; bigDivMod(toBig(a), toBig(b), q, r);
	return V::Bg(std::move(r));
}
static bool isZero(const V &v) { return v.t == V::I ? v.i == 0 : v.t == V::F ? v.f == 0 : false; }
static V vpow(const V &a, const V &b) {
	if (a.t != V::F && b.t == V::B && b.b.neg) return V::Int(0);
	if (a.t == V::F || b.t == V::F || (b.t == V::I && b.i < 0)) {
		double x = toD(a), y = toD(b);
		if (x == 0 && y < 0) throw Err{"DivisionByZeroError", "Division by zero: 0 cannot be raised to a negative power"};
		return V::Flt(std::pow(x, y));
	}
	// integer base, exponent >= 0
	if (b.t == V::I && b.i == 0) return V::Int(1);
	Big base = toBig(a);
	bool trivial = base.m.size() == 1 && base.m[0] <= 1 || base.m.empty();
	if (!trivial) {
		if (b.t == V::B || (unsigned long long)b.i * (base.bits() - 1) > (1ull << 21)) throw Err{"MemoryError", "Integer result too large for **"};
	} else if (b.t == V::B) { // 0, 1, -1
		if (base.m.empty()) return V::Int(0);
		return V::Int(base.neg ? (b.b.m[0] & 1 ? -1 : 1) : 1);
	}
	Big res = Big::from(1);
	int64_t e = b.i;
	while (e) {
		if (e & 1) res = bigMul(res, base);
		e >>= 1;
		if (e) base = bigMul(base, base);
	}
	return V::Bg(std::move(res));
}

// ---------------------------------------------------------------- tokens and parser
struct Token { int kind; std::string text; int64_t pos; }; // 0 num, 1 name, 2 op, 3 end
static bool isSpace(char c) { return c == ' ' || (c >= 9 && c <= 13); }
static bool isDigit(char c) { return c >= '0' && c <= '9'; }
static bool isAlpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

static std::vector<Token> tokenize(const std::string &s) {
	std::vector<Token> out;
	size_t i = 0, n = s.size();
	while (i < n) {
		char c = s[i];
		if (isSpace(c)) { i++; continue; }
		size_t start = i;
		if (isDigit(c) || (c == '.' && i + 1 < n && isDigit(s[i + 1]))) {
			while (i < n && (isDigit(s[i]) || s[i] == '.' || s[i] == '_')) i++;
			if (i < n && (s[i] == 'e' || s[i] == 'E')) {
				i++;
				if (i < n && (s[i] == '+' || s[i] == '-')) i++;
				while (i < n && isDigit(s[i])) i++;
			}
			std::string t;
			for (size_t k = start; k < i; k++) if (s[k] != '_') t.push_back(s[k]);
			out.push_back({0, t, (int64_t)start});
		} else if (isAlpha(c) || c == '_') {
			while (i < n && (isAlpha(s[i]) || isDigit(s[i]) || s[i] == '_')) i++;
			out.push_back({1, s.substr(start, i - start), (int64_t)start});
		} else if (s.compare(i, 2, "**") == 0 || s.compare(i, 2, "//") == 0) {
			i += 2;
			out.push_back({2, s.substr(start, 2), (int64_t)start});
		} else if (std::strchr("+-*/%^(),=!", c)) {
			i++;
			out.push_back({2, std::string(1, c), (int64_t)start});
		} else throw CalcError{std::string("unexpected character '") + c + "'", (int64_t)i};
	}
	out.push_back({3, "", (int64_t)n});
	return out;
}

class Calculator {
public:
	std::map<std::string, V> vars;
	Calculator() { vars["pi"] = V::Flt(M_PI); vars["e"] = V::Flt(M_E); }
	V eval(const std::string &line) {
		tokens = tokenize(line);
		i = 0; depth = 2;
		if (tokens.size() > 2 && tokens[0].kind == 1 && tokens[1].text == "=") {
			const std::string name = tokens[0].text;
			if (name == "pi" || name == "e") throw CalcError{name + " is a constant", 0};
			i = 2;
			V v = expr();
			expectEnd();
			vars[name] = v;
			return v;
		}
		V v = expr();
		expectEnd();
		vars["ans"] = v;
		return v;
	}

private:
	std::vector<Token> tokens;
	size_t i = 0;
	int depth = 0;
	struct Enter { int &d; Enter(int &d_) : d(d_) { if (++d > 20000) { d--; throw Err{"RecursionError", "Maximum recursion depth exceeded (20000 nested calls). Check the base case of the recursive function."}; } } ~Enter() { d--; } };

	const Token &peek() const { return tokens[i]; }
	bool accept(const char *text) {
		if (tokens[i].kind == 2 && tokens[i].text == text) { i++; return true; }
		return false;
	}
	void expectEnd() {
		const Token &t = peek();
		if (t.kind != 3) throw CalcError{"unexpected '" + t.text + "'", t.pos};
	}
	V expr() {
		Enter en(depth);
		V v = term();
		for (;;) {
			if (accept("+")) v = vadd(v, term());
			else if (accept("-")) v = vsub(v, term());
			else return v;
		}
	}
	V term() {
		Enter en(depth);
		V v = factor();
		for (;;) {
			int64_t pos = peek().pos;
			if (accept("*")) v = vmul(v, factor());
			else if (accept("//")) {
				V d = factor();
				if (toFloatChecked(d) == 0.0) throw CalcError{"division by zero", pos};
				v = vfloordiv(v, d);
			} else if (accept("/")) {
				V d = factor();
				if (toFloatChecked(d) == 0.0) throw CalcError{"division by zero", pos};
				if (v.t != V::F && d.t != V::F) { if (isZero(vmod(v, d))) v = vfloordiv(v, d); else v = V::Flt(bigTrueDiv(toBig(v), toBig(d))); }
				else v = V::Flt(toD(v) / toD(d));
			} else if (accept("%")) {
				V d = factor();
				if (toFloatChecked(d) == 0.0) throw CalcError{"modulo by zero", pos};
				v = vmod(v, d);
			} else return v;
		}
	}
	V factor() {
		Enter en(depth);
		if (accept("-")) return vneg(factor());
		if (accept("+")) return factor();
		V base = postfix();
		if (accept("**") || accept("^")) return vpow(base, factor());
		return base;
	}
	V postfix() {
		Enter en(depth);
		V v = atom();
		while (peek().text == "!") {
			int64_t pos = peek().pos;
			i++;
			if (v.t != V::F) { // a bigint counts as int here too
				if (v.t == V::B || v.i < 0 || v.i > 2000) throw CalcError{"factorial needs 0 .. 2000", pos};
				Big f = Big::from(1);
				for (int64_t k = 2; k < v.i + 1; k++) { // f * k, k < 2^32: one pass over the limbs
					uint64_t c = 0;
					for (auto &w : f.m) { c += (uint64_t)w * (uint64_t)k; w = (uint32_t)c; c >>= 32; }
					if (c) f.m.push_back((uint32_t)c);
				}
				v = V::Bg(std::move(f));
			} else throw CalcError{"factorial needs an integer", pos};
		}
		return v;
	}
	std::vector<double> args() {
		std::vector<double> out;
		if (!accept(")")) {
			do { out.push_back(toFloatChecked(expr())); } while (accept(","));
			if (!accept(")")) throw CalcError{"expected ')'", peek().pos};
		}
		return out;
	}
	V atom() {
		Enter en(depth);
		if (depth + 2 > 20000) throw Err{"RecursionError", "Maximum recursion depth exceeded (20000 nested calls). Check the base case of the recursive function."};
		const Token t = peek();
		i++;
		if (t.kind == 0) {
			if (t.text.find('.') != std::string::npos || t.text.find('e') != std::string::npos || t.text.find('E') != std::string::npos) {
				char *end; double d = std::strtod(t.text.c_str(), &end);
				if (t.text.empty() || *end || t.text == "." ) throw CalcError{"bad number '" + t.text + "'", t.pos};
				return V::Flt(d);
			}
			if (t.text.size() > 18) return V::Bg(bigFromDigits(t.text));
			return V::Int(std::stoll(t.text));
		}
		if (t.kind == 1) {
			if (accept("(")) {
				std::vector<double> a = args();
				if (t.text == "max" && !a.empty()) { double b = a[0]; for (double x : a) if (x > b) b = x; return V::Flt(b); }
				if (t.text == "hypot" && a.size() == 2) return V::Flt(std::hypot(a[0], a[1]));
				static const char *names[] = {"sqrt", "sin", "cos", "ln", "exp"};
				int which = -1;
				for (int k = 0; k < 5; k++) if (t.text == names[k]) which = k;
				if (which < 0) throw CalcError{"unknown function '" + t.text + "'", t.pos};
				if (a.size() != 1) throw CalcError{t.text + " takes 1 argument, got " + std::to_string(a.size()), t.pos};
				double x = a[0];
				switch (which) {
				case 0: if (x < 0) throw Err{"ValueError", "Math.Sqrt() argument cannot be negative"}; return V::Flt(std::sqrt(x));
				case 1: return V::Flt(std::sin(x));
				case 2: return V::Flt(std::cos(x));
				case 3: if (x < 0) throw Err{"ValueError", "Math.Log() argument cannot be negative"}; return V::Flt(std::log(x));
				default: return V::Flt(std::exp(x));
				}
			}
			auto it = vars.find(t.text);
			if (it == vars.end()) throw CalcError{"unknown name '" + t.text + "'", t.pos};
			return it->second;
		}
		if (t.kind == 2 && t.text == "(") {
			V v = expr();
			if (!accept(")")) throw CalcError{"expected ')'", peek().pos};
			return v;
		}
		throw CalcError{t.kind == 3 ? "unexpected end" : "unexpected '" + t.text + "'", t.pos};
	}
};

static std::string trimmed(const std::string &s) {
	size_t a = 0, b = s.size();
	while (a < b && isSpace(s[a])) a++;
	while (b > a && isSpace(s[b - 1])) b--;
	return s.substr(a, b - a);
}

int main(int argc, char **argv) {
	Calculator calc;
	if (argc == 3 && std::string(argv[1]) == "-e") {
		try { std::string r = show(calc.eval(argv[2])); std::fwrite(r.data(), 1, r.size(), stdout); std::fputc('\n', stdout); }
		catch (CalcError &e) { std::fprintf(stderr, "error at %lld: %s\n", (long long)e.pos, e.msg.c_str()); return 1; }
		catch (Err &e) { std::fprintf(stderr, "error: %s: %s\n", e.cls.c_str(), e.msg.c_str()); return 1; }
		return 0;
	}
	int64_t errors = 0;
	std::string out, line;
	std::ios::sync_with_stdio(false);
	while (std::getline(std::cin, line)) {
		std::string text = trimmed(line);
		if (text.empty() || text[0] == '#') continue;
		try { out += text + " = " + show(calc.eval(text)) + "\n"; }
		catch (CalcError &e) { errors++; out += text + "\n" + std::string(e.pos, ' ') + "^ " + e.msg + "\n"; }
		catch (Err &e) { errors++; out += text + ": " + e.cls + ": " + e.msg + "\n"; }
	}
	out += std::to_string(errors) + " error(s), " + std::to_string(calc.vars.size()) + " variables:";
	std::string sep = " ";
	for (auto &kv : calc.vars) { out += sep + kv.first; }
	out += "\n";
	std::fwrite(out.data(), 1, out.size(), stdout);
	return errors > 0 ? 1 : 0;
}
