// Fixed-width numbers: construction, conversion, printing and arithmetic. See include/ylang/fixed.hpp and docs/fixed-width-proto.md.
#include "ylang/fixed.hpp"
#include <bitset>
#include <cfloat>
#include <set>

uint8_t fwFromName(const std::string &n) {
	if (n == "byte")
		return FW_U8; // an alias: same kind, same typeof text
	for (uint8_t k = FW_I8; k <= FW_PTR; k++)
		if (n == fwName(k))
			return k;
	return FW_NONE;
}

std::string fwI128ToString(y_i128 v) {
	if (v == 0)
		return "0";
	bool neg = v < 0;
	y_u128 u = neg ? -(y_u128)v : (y_u128)v;
	std::string s;
	while (u) {
		s += char('0' + (int)(u % 10));
		u /= 10;
	}
	if (neg)
		s += '-';
	return std::string(s.rbegin(), s.rend());
}
std::string fwRangeText(uint8_t k) {
	if (fwIsFloat(k))
		return std::string(fwName(k)) + " (about +-" + (k == FW_F32 ? "3.4e38" : "1.8e308") + ")";
	return std::string(fwName(k)) + " (" + fwI128ToString(fwMin(k)) + " to " + fwI128ToString(fwMax(k)) + ")";
}
namespace {
bool isIntText(const std::string &t) {
	size_t i = !t.empty() && t[0] == '-';
	if (i >= t.size())
		return false;
	for (; i < t.size(); i++)
		if (t[i] < '0' || t[i] > '9')
			return false;
	return true;
}
y_u128 magOfText(const std::string &t, bool &neg) { // |value|; operands are at most 65 bits, so 128 bits hold it
	neg = t[0] == '-';
	y_u128 m = 0;
	for (size_t i = neg; i < t.size(); i++)
		m = m * 10 + (unsigned)(t[i] - '0');
	return m;
}
int bitLen(y_u128 u) {
	int n = 0;
	while (u) {
		n++;
		u = u >> 1;
	}
	return n;
}
// a value's bit count is the bits of its magnitude; zero counts as 1 bit (it still takes a bit to write)
std::string bitsText(int n) {
	if (n < 1)
		n = 1;
	return "(" + std::to_string(n) + (n == 1 ? " bit)" : " bits)");
}
} // namespace

// Shared by the VM, the native runtime and `--int-overflow=raise`: "A (n bits) op B (m bits) needs N bits, T holds W (signed: W-1+sign)".
// N is exact: the bits of the true result's magnitude, plus the sign bit when the result is negative or the type is signed.
// Empty when an operand is not an integer or the operator is not one with a closed form here (the caller then prints its plain text).
std::string fwOverflowDetail(const std::string &type, int width, bool isSigned, const char *op, const std::string &a, const std::string &b) {
	std::string o = op;
	bool neg = o == "neg";
	if (!isIntText(a) || (!neg && !isIntText(b)))
		return "";
	bool na, nb = false;
	y_u128 ma = magOfText(a, na), mb = neg ? (y_u128)0 : magOfText(b, nb);
	y_u128 mr = 0;
	bool rneg = false, big = false; // big: the magnitude passed 126 bits, only "more than 126" is printed
	if (neg) {
		mr = ma, rneg = !na;
	} else if (o == "+" || o == "-") {
		bool sb = o == "-" ? !nb : nb; // a + (signed b)
		if (na == sb)
			mr = ma + mb, rneg = na;
		else if (ma >= mb)
			mr = ma - mb, rneg = na;
		else
			mr = mb - ma, rneg = sb;
	} else if (o == "*") {
		mr = ma * mb, rneg = na != nb; // 64 x 64 bits: no wrap in 128
	} else if (o == "//") {
		if (mb == 0)
			return "";
		mr = ma / mb, rneg = na != nb;
	} else if (o == "<<") {
		if (nb || mb > 200)
			return "";
		int n = bitLen(ma) + (int)mb;
		if (n > 126)
			big = true;
		else
			mr = ma << (int)mb, rneg = na;
	} else if (o == "**") {
		if (nb || mb > 1000)
			return "";
		y_u128 r = 1;
		for (int i = 0; i < (int)mb && !big; i++) {
			if (bitLen(r) + bitLen(ma) > 126)
				big = true;
			else
				r = r * ma;
		}
		mr = r, rneg = na && ((int)mb & 1);
	} else
		return "";
	int needs = 0;
	if (!big) {
		if (mr == 0)
			rneg = false;
		needs = (rneg || isSigned) ? (rneg ? bitLen(mr - 1) : bitLen(mr)) + 1 : bitLen(mr);
	}
	std::string res = neg ? "-(" + a + ") " + bitsText(bitLen(ma)) : a + " " + bitsText(bitLen(ma)) + " " + op + " " + b + " " + bitsText(bitLen(mb));
	std::string need = big ? "more than 126 bits" : std::to_string(needs) + (needs == 1 ? " bit" : " bits");
	std::string holds = type + " holds " + std::to_string(width) + (isSigned ? " (signed: " + std::to_string(width - 1) + "+sign)" : " (unsigned)");
	return res + " needs " + need + ", " + holds;
}
std::string fwArithOverflowMsg(uint8_t k, const char *op, const std::string &a, const std::string &b) {
	std::string d = fwIsFloat(k) ? "" : fwOverflowDetail(fwName(k), fwBits(k), fwIsSigned(k), op, a, b);
	if (!d.empty())
		return std::string(fwName(k)) + " overflow: " + d;
	return std::string(fwName(k)) + " overflow: " + a + " " + op + " " + b + " does not fit " + fwRangeText(k);
}
std::string fwNegOverflowMsg(uint8_t k, const std::string &a) {
	std::string d = fwIsFloat(k) ? "" : fwOverflowDetail(fwName(k), fwBits(k), fwIsSigned(k), "neg", a, "");
	if (!d.empty())
		return std::string(fwName(k)) + " overflow: " + d;
	return std::string(fwName(k)) + " overflow: -(" + a + ") does not fit " + fwRangeText(k);
}
std::string fwCtorOverflowMsg(uint8_t k, const std::string &shown) {
	return std::string(fwName(k)) + "(" + shown + ") does not fit " + fwRangeText(k);
}

// int(x) of a bigint that does not fit 64 bits (one text for the VM and both native runtimes); same form as fwOverflowDetail
std::string fwBigToIntMsg(const BigIntObject &b) {
	size_t top = b.chunks.size() - 1;
	int bits = (int)top * 32;
	for (uint32_t t = b.chunks[top]; t; t >>= 1)
		bits++;
	int ones = 0;
	for (uint32_t c : b.chunks)
		ones += (int)std::bitset<32>(c).count();
	int needs = b.isNegative && ones == 1 ? bits : bits + 1; // -(2**k) needs k+1 bits in two's complement
	std::string shown = b.chunks.size() > 4 ? std::string(b.isNegative ? "-" : "") + "..." : valueToString(Value::BigInt(std::make_shared<BigIntObject>(b)));
	return "int overflow: int(" + shown + ") " + bitsText(bits) + " needs " + std::to_string(needs) + " bits, int holds 64 (signed: 63+sign)";
}

Value Value::Fixed(uint8_t kind, long long bits) {
	Value v;
	v.type = ValueType::FIXED;
	v.fw = kind;
	v.iVal = bits;
	return v;
}
Value Value::FixedFloat(uint8_t kind, double d) {
	Value v;
	v.type = ValueType::FIXED;
	v.fw = kind;
	v.fVal = kind == FW_F32 ? (double)(float)d : d;
	return v;
}
Value fixedFromDouble(uint8_t k, double d) { return Value::FixedFloat(k, d); }
Value fixedFromInt128(uint8_t k, y_i128 v, uint8_t flags) {
	if (fwIsFloat(k))
		return Value::FixedFloat(k, (double)v);
	if (!fwFits(k, v))
		throw OverflowError(fwCtorOverflowMsg(k, fwI128ToString(v)), 0, 0);
	Value r = Value::Fixed(k, (long long)(unsigned long long)v);
	r.fw |= flags & FW_PROMOTE;
	return r;
}

bool bigToI128(const Value &v, y_i128 &out) {
	std::string s = bigIntToString(static_cast<BigIntObject *>(v.ref.get()));
	size_t digits = s.size() - (s[0] == '-');
	if (digits > 38)
		return false;
	y_i128 r = 0;
	for (size_t i = s[0] == '-'; i < s.size(); i++)
		r = r * 10 + (s[i] - '0');
	out = s[0] == '-' ? -r : r;
	return true;
}

Value fixedToPlain(const Value &v) {
	uint8_t k = fwKind(v);
	if (k == FW_PTR)
		throw TypeError("a ptr cannot be turned into a number", 0, 0);
	if (fwIsFloat(k))
		return Value::Float(v.fVal);
	if (k == FW_U64 && (unsigned long long)v.iVal > (unsigned long long)LLONG_MAX)
		return Value::BigInt(fwI128ToString(fixedInt(v)));
	return Value::Int(v.iVal);
}

std::string fixedToString(const Value &v) {
	uint8_t k = fwKind(v);
	if (k == FW_PTR) {
		char buf[32];
		std::snprintf(buf, sizeof buf, "ptr(0x%llx)", (unsigned long long)v.iVal);
		return buf;
	}
	if (k == FW_F32)
		return formatNumber(v.fVal, true);
	if (k == FW_F64)
		return formatNumber(v.fVal);
	return fwI128ToString(fixedInt(v));
}

Value fixedConvert(uint8_t k, const Value &x) {
	if (k == FW_PTR) { // ptr(0) is the null pointer; a ptr converts to itself; nothing else becomes a pointer
		if (x.type == ValueType::FIXED && fwKind(x) == FW_PTR)
			return x;
		if (x.type == ValueType::NONE || (x.type == ValueType::INT && x.iVal == 0))
			return Value::Fixed(FW_PTR, 0);
		throw TypeError("ptr() takes 0, None or a ptr: an address cannot be made from a " + std::string(typeName(x.type)) + "()", 0, 0);
	}
	if (x.type == ValueType::FIXED && fwKind(x) == FW_PTR)
		throw TypeError("a ptr cannot be converted to " + std::string(fwName(k)), 0, 0);
	if (fwIsFloat(k)) {
		double d;
		if (x.type == ValueType::FIXED)
			d = fwIsFloat(fwKind(x)) ? x.fVal : (double)fixedInt(x);
		else if (x.type == ValueType::BIGINT) {
			d = x.asFloat();
			if (std::isinf(d))
				throw OverflowError("int too large to convert to " + std::string(fwName(k)), 0, 0);
		} else if (x.type == ValueType::INT || x.type == ValueType::FLOAT || x.type == ValueType::BOOL)
			d = x.asFloat();
		else
			throw TypeError("Cannot convert " + std::string(typeName(x.type)) + "() to " + fwName(k), 0, 0);
		if (k == FW_F32 && std::isfinite(d) && std::fabs(d) > (double)FLT_MAX) // rounds to inf: a constructor refuses what arithmetic would turn into inf
			throw OverflowError(fwCtorOverflowMsg(k, formatNumber(d)), 0, 0);
		return Value::FixedFloat(k, d);
	}
	y_i128 i;
	if (x.type == ValueType::FIXED && !fwIsFloat(fwKind(x)))
		i = fixedInt(x);
	else if (x.type == ValueType::INT)
		i = x.iVal;
	else if (x.type == ValueType::BOOL)
		i = x.bVal ? 1 : 0;
	else if (x.type == ValueType::BIGINT) {
		if (!bigToI128(x, i))
			throw OverflowError(std::string(fwName(k)) + "(" + valueToString(x) + ") does not fit " + fwRangeText(k), 0, 0);
	} else if (x.type == ValueType::FLOAT || (x.type == ValueType::FIXED && fwIsFloat(fwKind(x)))) {
		double d = x.fVal;
		if (std::isnan(d))
			throw ValueError("Cannot convert nan to " + std::string(fwName(k)), 0, 0);
		if (std::isinf(d) || std::fabs(d) >= 1.7e38)
			throw OverflowError(fwCtorOverflowMsg(k, formatNumber(d)), 0, 0);
		i = (y_i128)d; // truncates toward zero, like int()
		if (!fwFits(k, i))
			throw OverflowError(fwCtorOverflowMsg(k, formatNumber(d)), 0, 0);
		return Value::Fixed(k, (long long)(unsigned long long)i);
	} else
		throw TypeError("Cannot convert " + std::string(typeName(x.type)) + "() to " + fwName(k), 0, 0);
	if (!fwFits(k, i))
		throw OverflowError(fwCtorOverflowMsg(k, fwI128ToString(i)), 0, 0);
	return Value::Fixed(k, (long long)(unsigned long long)i);
}

Value fixedNegate(const Value &v) {
	uint8_t k = fwKind(v);
	if (fwIsFloat(k))
		return Value::FixedFloat(k, -v.fVal);
	if (g_fixedRelease)
		return Value::Fixed(k, fixedWrapBits(k, -fixedInt(v)));
	if (!fwIsSigned(k))
		throw OverflowError(std::string("cannot negate ") + fwName(k) + ": an unsigned value has no negative", 0, 0);
	y_i128 r = -fixedInt(v);
	if (!fwFits(k, r)) {
		if (v.fw & FW_PROMOTE) {
			Value w = Value::Fixed(FW_I64, 0);
			for (uint8_t n = k; n < FW_I64; n++)
				if (fwFits(n + 1, r)) {
					w = Value::Fixed(n + 1, (long long)r);
					w.fw |= FW_PROMOTE;
					return w;
				}
			return Value::BigInt(fwI128ToString(r));
		}
		throw OverflowError(fwNegOverflowMsg(k, fwI128ToString(fixedInt(v))), 0, 0);
	}
	Value out = Value::Fixed(k, (long long)r);
	out.fw |= v.fw & FW_PROMOTE;
	return out;
}
Value fixedBitNot(const Value &v) {
	uint8_t k = fwKind(v);
	if (fwIsFloat(k))
		throw TypeError("Bitwise NOT requires an integer", 0, 0);
	Value out = Value::Fixed(k, (long long)(unsigned long long)(fwIsSigned(k) ? -fixedInt(v) - 1 : fwMax(k) - fixedInt(v)));
	out.fw |= v.fw & FW_PROMOTE;
	return out;
}

// the low bits of r as kind k (two's complement), as the long long stored in the Value
long long fixedWrapBits(uint8_t k, y_i128 r) {
	int bits = fwBits(k);
	unsigned long long u = (unsigned long long)(y_u128)r;
	if (bits < 64) {
		u &= (1ULL << bits) - 1;
		if (fwIsSigned(k) && (u >> (bits - 1)))
			u |= ~((1ULL << bits) - 1);
	}
	return (long long)u;
}
FixedArith fixedArith(char op, const Value &a, const Value &b) {
	uint8_t k = fwKind(a);
	y_i128 x = fixedInt(a), y = op == 'n' || op == '<' ? 0 : fixedInt(b), r = 0, wrapR = 0;
	bool haveWrap = false;
	FixedArith o;
	switch (op) {
	case '+': r = x + y; break;
	case '-': r = x - y; break;
	case '*': if (y128_mul_overflow(x, y, &r)) { r = (y_i128)1 << 126; o.over = true; wrapR = (y_i128)((y_u128)x * (y_u128)y); haveWrap = true; } break; // the low bits of the true product
	case 'n': r = -x; break;
	case '<': { // shl by b (a count; the caller validated it): the bits shifted out are lost, `over` means the count reached the width
		unsigned long long n = (unsigned long long)fixedInt(b) % fwBits(k); // NOLINT(clang-analyzer-core.DivideZero): an int kind has 8 to 64 bits
		o.wrap = Value::Fixed(k, fixedWrapBits(k, (y_i128)((y_u128)x << n)));
		o.sat = o.wrap;
		o.over = (unsigned long long)fixedInt(b) >= (unsigned long long)fwBits(k);
		return o;
	}
	default: break;
	}
	o.over = o.over || !fwFits(k, r);
	o.wrap = Value::Fixed(k, fixedWrapBits(k, haveWrap ? wrapR : r));
	o.sat = Value::Fixed(k, (long long)(unsigned long long)(r < fwMin(k) ? fwMin(k) : r > fwMax(k) ? fwMax(k) : r));
	return o;
}

Value fixedAwareCall(const std::string &fn, const std::vector<Value> &args, const NativeFunc &core, int l, int c) {
	std::vector<Value> plain;
	const Value *first = nullptr;
	for (const auto &a : args) {
		if (a.type == ValueType::FIXED) {
			if (!first)
				first = &a;
			plain.push_back(fixedToPlain(a));
		} else
			plain.push_back(a);
	}
	return fixedResult(fn, fwKind(*first), core(plain, l, c));
}
Value fixedResult(const std::string &fn, uint8_t k, const Value &r) {
	std::string base = fn.substr(fn.rfind('.') == std::string::npos ? 0 : fn.rfind('.') + 1);
	for (auto &ch : base)
		ch = (char)tolower((unsigned char)ch);
	static const std::set<std::string> keep = {"abs", "round", "floor", "ceil", "trunc", "min", "max", "clamp"};
	if (r.type != ValueType::INT && r.type != ValueType::FLOAT)
		return r; // bigint, containers, bools, strings stay as they are
	if (base == "bisect_left" || base == "bisect_right")
		return r; // a position in a list, as the one of `index()`: an int whatever the elements are
	if (keep.count(base)) {
		if (fwIsFloat(k))
			return Value::FixedFloat(k, r.asFloat());
		if (r.type == ValueType::INT)
			return fixedFromInt128(k, r.iVal); // abs(int8(-128)) does not fit: OverflowError
		return Value::FixedFloat(FW_F64, r.fVal);
	}
	if (r.type == ValueType::INT)
		return Value::Fixed(FW_I64, r.iVal);
	return Value::FixedFloat(FW_F64, r.fVal);
}

void fixedRangeBounds(Value &start, Value &end, Value &step) {
	Value *a[3] = {&start, &end, &step};
	uint8_t fk = FW_NONE;
	for (Value *v : a)
		if (v->type == ValueType::FIXED) {
			if (fwIsFloat(fwKind(*v)))
				throw TypeError(std::string("range needs integer bounds, got ") + fwName(fwKind(*v)), 0, 0);
			if (fk != FW_NONE && fk != fwKind(*v))
				throw TypeError(std::string("range bounds have different fixed-width types (") + fwName(fk) + " and " + fwName(fwKind(*v)) + "): cast them to one type", 0, 0);
			fk = fwKind(*v);
		}
	for (Value *v : a) {
		if (v->type == ValueType::INT && !fwFits(fk, v->iVal))
			throw OverflowError(fwCtorOverflowMsg(fk, std::to_string(v->iVal)), 0, 0);
		if (v->type == ValueType::FIXED)
			*v = fixedToPlain(*v);
	}
}

namespace {
struct Num {
	uint8_t k;	 // FW_* ; a plain int counts as int64 and a plain float as float64 until it adopts the other operand's kind
	bool plain;
	bool flt;
	y_i128 i;
	double d;
	uint8_t promote;
	bool lit = false;	  // a plain operand written as a number in the source (FW_LITERAL)
	bool varAdopted = false; // a plain variable that took the other operand's kind
	const char *label() const { return plain || varAdopted ? (flt ? (varAdopted ? "float variable" : "float") : (varAdopted ? "int variable" : "int")) : fwName(k); }
};
bool load(const Value &v, Num &n) {
	n.promote = 0;
	if (v.type == ValueType::FIXED) {
		n.k = fwKind(v);
		n.plain = false;
		n.flt = fwIsFloat(n.k);
		n.i = n.flt ? 0 : fixedInt(v);
		n.d = n.flt ? v.fVal : 0;
		n.promote = v.fw & FW_PROMOTE;
		return true;
	}
	if (v.type == ValueType::INT) {
		n.k = FW_I64, n.plain = true, n.flt = false, n.i = v.iVal, n.d = 0, n.lit = (v.fw & FW_LITERAL) != 0;
		return true;
	}
	if (v.type == ValueType::FLOAT) {
		n.k = FW_F64, n.plain = true, n.flt = true, n.i = 0, n.d = v.fVal, n.lit = (v.fw & FW_LITERAL) != 0;
		return true;
	}
	return false;
}
// a plain number that fits the other operand's type takes that type (`x + 1` with x: uint8 needs no cast)
bool adopt(Num &p, const Num &o) {
	if (!p.plain || o.plain)
		return false;
	if (!p.flt && !o.flt && fwFits(o.k, p.i)) {
		p.k = o.k, p.plain = false;
		return true;
	}
	if (!p.flt && !o.flt && o.promote && (p.i >= 0 || fwIsSigned(o.k))) { // `T | bigint`: the plain int takes the smallest wider kind of the same signedness (no warning, the result widens)
		uint8_t n = o.k, last = fwIsSigned(o.k) ? FW_I64 : FW_U64;
		while (n != last && !fwFits(n, p.i))
			n++;
		p.k = n, p.plain = false;
		return true;
	}
	if (!p.flt && o.flt) { // an int literal for a float: only when the float holds it exactly
		y_i128 lim = o.k == FW_F32 ? ((y_i128)1 << 24) : ((y_i128)1 << 53);
		if (p.i >= -lim && p.i <= lim) {
			p.k = o.k, p.plain = false, p.flt = true, p.d = (double)p.i;
			return true;
		}
		return false;
	}
	if (p.flt && o.flt) { // a plain float takes float32 unless it is out of float32's range
		if (o.k == FW_F64 || !std::isfinite(p.d) || std::fabs(p.d) <= (double)FLT_MAX) {
			p.k = o.k, p.plain = false;
			if (o.k == FW_F32)
				p.d = (double)(float)p.d;
			return true;
		}
	}
	return false;
}
uint8_t signedOf(int bits) { return bits <= 8 ? FW_I8 : bits <= 16 ? FW_I16 : bits <= 32 ? FW_I32 : FW_I64; }
uint8_t commonKind(uint8_t a, uint8_t b) {
	if (a == b)
		return a;
	bool fa = fwIsFloat(a), fb = fwIsFloat(b);
	if (fa && fb)
		return FW_F64;
	if (fa || fb) {
		uint8_t f = fa ? a : b, n = fa ? b : a;
		return f == FW_F32 && fwBits(n) <= 16 ? FW_F32 : FW_F64;
	}
	if (fwIsSigned(a) == fwIsSigned(b))
		return fwBits(a) >= fwBits(b) ? a : b;
	uint8_t s = fwIsSigned(a) ? a : b, u = fwIsSigned(a) ? b : a;
	return signedOf(std::max(fwBits(s), 2 * fwBits(u)));
}
void warnMix(const Num &a, const Num &b, uint8_t res, const char *op) {
	static std::set<std::string> seen; // each distinct mix is reported once per run
	std::string msg = std::string("mixed number types in '") + op + "': " + a.label() + " and " + b.label() + " computed as " + fwName(res) + "; write an explicit cast (strict mode requires one)";
	if (seen.insert(msg).second)
		printWarning(RuntimeWarning(msg, 0, 0));
}
const char *opSym(TokenType op) {
	switch (op) {
	case TokenType::PLUS: return "+";
	case TokenType::MINUS: return "-";
	case TokenType::STAR: return "*";
	case TokenType::SLASH: return "/";
	case TokenType::FLOOR_DIV: return "//";
	case TokenType::MOD: return "%";
	case TokenType::POW: return "**";
	case TokenType::BITWISE_AND: return "&&";
	case TokenType::BITWISE_OR: return "||";
	case TokenType::BITWISE_XOR: return "^^";
	case TokenType::BITWISE_SHL: return "<<";
	case TokenType::BITWISE_SHR: return ">>";
	default: return "?";
	}
}
// store r as kind k; with the promote flag an overflowing int widens (same signedness) and past 64 bits becomes a BigInt
Value finish(uint8_t k, y_i128 r, uint8_t promote, TokenType op, const Num &a, const Num &b) {
	if (fwFits(k, r)) {
		Value v = Value::Fixed(k, (long long)(unsigned long long)r);
		v.fw |= promote;
		return v;
	}
	if (g_fixedRelease)
		return Value::Fixed(k, fixedWrapBits(k, r));
	if (promote) {
		for (uint8_t n = k; n != FW_I64 && n != FW_U64;) {
			n++;
			if (fwFits(n, r)) {
				Value v = Value::Fixed(n, (long long)(unsigned long long)r);
				v.fw |= promote;
				return v;
			}
		}
		return Value::BigInt(fwI128ToString(r));
	}
	std::string as = a.flt ? formatNumber(a.d) : fwI128ToString(a.i), bs = b.flt ? formatNumber(b.d) : fwI128ToString(b.i);
	throw OverflowError(fwArithOverflowMsg(k, opSym(op), as, bs), 0, 0);
}
// exact integer power; false: the result does not fit 127 bits
bool ipow(y_i128 base, y_i128 e, y_i128 &out) {
	y_i128 r = 1;
	while (e) {
		if ((e & 1) && y128_mul_overflow(r, base, &r))
			return false;
		e >>= 1;
		if (e && y128_mul_overflow(base, base, &base))
			return false;
	}
	out = r;
	return true;
}
} // namespace

bool fixedBinary(TokenType op, const Value &a, const Value &b, Value &out) {
	bool arith = op == TokenType::PLUS || op == TokenType::MINUS || op == TokenType::STAR || op == TokenType::SLASH || op == TokenType::FLOOR_DIV || op == TokenType::MOD || op == TokenType::POW ||
					 op == TokenType::BITWISE_AND || op == TokenType::BITWISE_OR || op == TokenType::BITWISE_XOR || op == TokenType::BITWISE_SHL || op == TokenType::BITWISE_SHR;
	bool order = op == TokenType::LT || op == TokenType::LTE || op == TokenType::GT || op == TokenType::GTE;
	if ((arith || order) && ((a.type == ValueType::FIXED && fwKind(a) == FW_PTR) || (b.type == ValueType::FIXED && fwKind(b) == FW_PTR)))
		throw TypeError("a ptr has no arithmetic or ordering: only === and !== (and `is None` tests) work on it", 0, 0);
	if (!arith && !order)
		return false; // ==, ===, and, or: the generic code (a fixed value is truthy when non-zero; === needs the same kind)
	auto numeric = [](const Value &v) { return v.type == ValueType::FIXED || v.type == ValueType::INT || v.type == ValueType::FLOAT || v.type == ValueType::BIGINT; };
	if (op == TokenType::STAR) { // "ab" * uint8(3)
		if (a.type == ValueType::STRING && b.type == ValueType::FIXED && !fwIsFloat(fwKind(b))) {
			out = EvaluateConstBinary(op, a, fixedToPlain(b));
			return true;
		}
	}
	if (!numeric(a) || !numeric(b))
		return false;
	if (order || a.type == ValueType::BIGINT || b.type == ValueType::BIGINT) { // exact across kinds, or a bigint partner: both leave the fixed world as plain numbers
		out = EvaluateConstBinary(op, a.type == ValueType::FIXED ? fixedToPlain(a) : a, b.type == ValueType::FIXED ? fixedToPlain(b) : b);
		return true;
	}
	Num x, y;
	load(a, x);
	load(b, y);
	uint8_t promote = x.promote | y.promote;
	if (op == TokenType::BITWISE_SHL || op == TokenType::BITWISE_SHR) {
		if (x.plain || x.flt || y.flt) {
			if (x.flt || y.flt)
				return false;
			out = EvaluateConstBinary(op, a.type == ValueType::FIXED ? fixedToPlain(a) : a, b.type == ValueType::FIXED ? fixedToPlain(b) : b);
			return true;
		}
		if (y.i < 0)
			throw std::runtime_error("Negative shift count");
		y_i128 r;
		if (op == TokenType::BITWISE_SHL) {
			if (x.i == 0)
				r = 0;
			else if (y.i >= 120)
				r = (y_i128)1 << 126; // certainly too large for any kind
			else if (y128_mul_overflow(x.i, (y_i128)1 << (int)y.i, &r))
				r = (y_i128)1 << 126;
			return out = finish(x.k, r, promote, op, x, y), true;
		}
		r = y.i >= 127 ? (x.i < 0 ? -1 : 0) : (x.i >> (int)y.i);
		return out = finish(x.k, r, promote, op, x, y), true;
	}
	bool mixed = false;
	bool widened = false; // a plain int took a wider kind because the other operand may widen: not a mix
	bool varAdopt = false; // a plain variable (not a literal) met a fixed-width value: it adopts the kind but the VM warns
	if (x.plain) {
		bool lit = x.lit;
		bool ad = adopt(x, y);
		widened = ad && x.k != y.k;
		if (ad && !lit && !widened)
			varAdopt = x.varAdopted = true;
	} else if (y.plain) {
		bool lit = y.lit;
		bool ad = adopt(y, x);
		widened = ad && x.k != y.k;
		if (ad && !lit && !widened)
			varAdopt = y.varAdopted = true;
	}
	uint8_t k = x.k;
	if (x.plain != y.plain || x.k != y.k || x.plain) {
		k = commonKind(x.k, y.k);
		// ruling 14 (2026-12-14): uint64 mixed with a signed kind has no common 64-bit kind: the sum is computed exactly and must fit the LEFT operand's kind
		if (!x.plain && !y.plain && !fwIsFloat(x.k) && !fwIsFloat(y.k) && fwIsSigned(x.k) != fwIsSigned(y.k) && (x.k == FW_U64 || y.k == FW_U64))
			k = x.k;
		mixed = !widened;
	} else if (varAdopt)
		mixed = true;
	if (mixed)
		warnMix(x, y, k, opSym(op));
	bool flt = fwIsFloat(k);
	if (!flt && (x.flt || y.flt))
		flt = true;
	if (op == TokenType::BITWISE_AND || op == TokenType::BITWISE_OR || op == TokenType::BITWISE_XOR) {
		if (flt)
			return false;
		y_i128 r = op == TokenType::BITWISE_AND ? (x.i & y.i) : op == TokenType::BITWISE_OR ? (x.i | y.i) : (x.i ^ y.i);
		return out = finish(k, r, promote, op, x, y), true;
	}
	if (!flt) {
		y_i128 p = x.i, q = y.i, r = 0;
		switch (op) {
		case TokenType::PLUS: r = p + q; break;
		case TokenType::MINUS: r = p - q; break;
		case TokenType::STAR:
			if (y128_mul_overflow(p, q, &r)) {
				if (promote && !g_fixedRelease) // `T | bigint`: the product past 127 bits is exact
					return out = BigIntObject::mul(Value::BigInt(fwI128ToString(p)), Value::BigInt(fwI128ToString(q))), true;
				r = g_fixedRelease ? (y_i128)((y_u128)p * (y_u128)q) : (y_i128)1 << 126; // a release build keeps the low bits of the true product
			}
			break;
		case TokenType::SLASH: { // int / int is a float64, as plain ints give a float
			if (q == 0)
				throw std::runtime_error("Division by zero");
			return out = Value::FixedFloat(FW_F64, (double)p / (double)q), true;
		}
		case TokenType::FLOOR_DIV: {
			if (q == 0)
				throw std::runtime_error("Division by zero");
			r = p / q;
			if ((p % q != 0) && ((p < 0) != (q < 0)))
				r -= 1;
			k = FW_I64; // `//` gives int64 unless the operands are cast
			break;
		}
		case TokenType::MOD: {
			if (q == 0)
				throw std::runtime_error("Modulo by zero");
			r = p % q;
			if (r != 0 && ((r < 0) != (q < 0)))
				r += q;
			break;
		}
		case TokenType::POW: {
			if (q < 0) {
				if (p == 0)
					throw std::runtime_error("Division by zero: 0 cannot be raised to a negative power");
				return out = Value::FixedFloat(FW_F64, std::pow((double)p, (double)q)), true;
			}
			if (!ipow(p, q, r)) {
				r = (y_i128)1 << 126;
				if (g_fixedRelease) { // the low bits of the true power (repeated squaring modulo 2^128)
					y_u128 acc = 1, base = (y_u128)p;
					for (y_i128 e = q; e; e >>= 1) {
						if (e & 1)
							acc *= base;
						base *= base;
					}
					r = (y_i128)acc;
				}
			}
			break;
		}
		default: return false;
		}
		return out = finish(k, r, promote, op, x, y), true;
	}
	// float arithmetic in the common kind: float32 computes in double and rounds, which is exact for + - * /
	double p = x.flt ? x.d : (double)x.i, q = y.flt ? y.d : (double)y.i;
	if (k == FW_F32) {
		p = (double)(float)p;
		q = (double)(float)q;
	}
	if (!fwIsFloat(k))
		k = FW_F64; // (an int op float always lands on a float kind)
	auto floorMod = [](double u, double v) {
		double r = std::fmod(u, v);
		return (r != 0 && ((r < 0) != (v < 0))) ? r + v : r;
	};
	switch (op) {
	case TokenType::PLUS: return out = Value::FixedFloat(k, p + q), true;
	case TokenType::MINUS: return out = Value::FixedFloat(k, p - q), true;
	case TokenType::STAR: return out = Value::FixedFloat(k, p * q), true;
	case TokenType::SLASH:
		if (q == 0.0)
			throw std::runtime_error("Division by zero");
		return out = Value::FixedFloat(FW_F64, p / q), true; // `/` gives float64 unless the operands are cast
	case TokenType::FLOOR_DIV:
		if (q == 0.0)
			throw std::runtime_error("Division by zero");
		return out = fixedConvert(FW_I64, floorToInt(p / q)), true; // `//` gives int64 (OverflowError when the quotient does not fit)
	case TokenType::MOD:
		if (q == 0.0)
			throw std::runtime_error("Modulo by zero");
		return out = Value::FixedFloat(k, floorMod(p, q)), true;
	case TokenType::POW:
		if (p == 0.0 && q < 0)
			throw std::runtime_error("Division by zero: 0 cannot be raised to a negative power");
		return out = Value::FixedFloat(k, std::pow(p, q)), true;
	default: return false;
	}
}
