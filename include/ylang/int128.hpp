#pragma once
// y_i128 / y_u128: 128-bit integers. GCC and Clang have __int128; MSVC does not, so there they are a small
// two-limb class with the same operators. YLANG_SOFT_I128 forces the class on any compiler (used to test it on Linux).
#if defined(__GNUC__) || defined(__clang__)
#define Y128_FREXP __builtin_frexp // the builtins: no <cmath> (a native program parses it at every compile)
#define Y128_LDEXP __builtin_ldexp
#else
#include <cmath>
#define Y128_FREXP std::frexp
#define Y128_LDEXP std::ldexp
#endif
#include <type_traits>

#if (defined(_MSC_VER) && !defined(__clang__)) || defined(YLANG_SOFT_I128)
#define YLANG_HAS_SOFT_I128 1
#include <cstdint>
namespace ylang_i128 {
typedef unsigned long long u64;
// 64 x 64 -> 128 bits, portable (32-bit limbs)
inline u64 mul64(u64 a, u64 b, u64 &hi) {
	u64 a0 = a & 0xFFFFFFFFULL, a1 = a >> 32, b0 = b & 0xFFFFFFFFULL, b1 = b >> 32;
	u64 p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
	u64 mid = (p00 >> 32) + (p01 & 0xFFFFFFFFULL) + (p10 & 0xFFFFFFFFULL);
	hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
	return (p00 & 0xFFFFFFFFULL) | (mid << 32);
}
template <bool S> struct W {
	u64 lo = 0, hi = 0;
	W() = default;
	template <class T, class = typename std::enable_if<std::is_integral<T>::value>::type> W(T v) {
		lo = (u64)v;
		hi = (std::is_signed<T>::value && v < 0) ? ~0ULL : 0ULL;
	}
	template <class T, class = typename std::enable_if<std::is_floating_point<T>::value>::type, class = void> W(T d) { fromDouble((double)d); }
	template <bool S2> explicit W(const W<S2> &o) : lo(o.lo), hi(o.hi) {}
	bool neg() const { return S && (hi >> 63); }
	static W make(u64 l, u64 h) { W r; r.lo = l; r.hi = h; return r; }
	W mag() const { return neg() ? -*this : *this; }
	void fromDouble(double d) {
		bool n = d < 0;
		if (n) d = -d;
		if (!(d >= 1.0)) { lo = hi = 0; return; }
		if (d < 18446744073709551616.0) { lo = (u64)d; hi = 0; }
		else {
			int e;
			double m = Y128_FREXP(d, &e); // d = m * 2^e, 0.5 <= m < 1
			u64 mant = (u64)Y128_LDEXP(m, 53);
			int sh = e - 53; // >= 11 here
			if (sh >= 128) { lo = hi = ~0ULL; }
			else { W t(mant); t = t << sh; lo = t.lo; hi = t.hi; }
		}
		if (n) { W t = -*this; lo = t.lo; hi = t.hi; }
	}
	double toDouble() const {
		W m = mag();
		double r;
		if (m.hi == 0) r = (double)m.lo;
		else {
			int n = 127 - clz64(m.hi); // bit index of the top set bit
			int shift = n - 63;
			W t = m >> shift;
			u64 top = t.lo;
			W back = t << shift;
			if (back.lo != m.lo || back.hi != m.hi) top |= 1; // sticky
			r = Y128_LDEXP((double)top, shift);
		}
		return neg() ? -r : r;
	}
	static int clz64(u64 x) { int n = 0; if (!x) return 64; while (!(x >> 63)) { x <<= 1; n++; } return n; }
	template <class T, class = typename std::enable_if<std::is_integral<T>::value>::type> explicit operator T() const { return (T)lo; }
	template <class T, class = typename std::enable_if<std::is_floating_point<T>::value>::type, class = void> explicit operator T() const { return (T)toDouble(); }
	explicit operator bool() const { return lo || hi; }

	friend W operator~(W a) { return make(~a.lo, ~a.hi); }
	friend W operator-(W a) { a = ~a; return a + W(1); }
	friend W operator+(W a, W b) { u64 l = a.lo + b.lo; return make(l, a.hi + b.hi + (l < a.lo)); }
	friend W operator-(W a, W b) { u64 l = a.lo - b.lo; return make(l, a.hi - b.hi - (a.lo < b.lo)); }
	friend W operator*(W a, W b) {
		u64 h;
		u64 l = mul64(a.lo, b.lo, h);
		return make(l, h + a.lo * b.hi + a.hi * b.lo);
	}
	friend W operator&(W a, W b) { return make(a.lo & b.lo, a.hi & b.hi); }
	friend W operator|(W a, W b) { return make(a.lo | b.lo, a.hi | b.hi); }
	friend W operator^(W a, W b) { return make(a.lo ^ b.lo, a.hi ^ b.hi); }
	W operator<<(int n) const {
		n &= 127;
		if (n == 0) return *this;
		if (n >= 64) return make(0, lo << (n - 64));
		return make(lo << n, (hi << n) | (lo >> (64 - n)));
	}
	W operator>>(int n) const {
		n &= 127;
		if (n == 0) return *this;
		u64 fill = neg() ? ~0ULL : 0ULL;
		if (n >= 64) return make(n == 64 ? hi : (S ? (u64)((long long)hi >> (n - 64)) : hi >> (n - 64)), fill);
		u64 nh = S ? (u64)((long long)hi >> n) : hi >> n;
		return make((lo >> n) | (hi << (64 - n)), nh);
	}
	static bool ult(const W &a, const W &b) { return a.hi != b.hi ? a.hi < b.hi : a.lo < b.lo; }
	friend bool operator==(W a, W b) { return a.lo == b.lo && a.hi == b.hi; }
	friend bool operator!=(W a, W b) { return !(a == b); }
	friend bool operator<(W a, W b) { return S ? (a.hi != b.hi ? (long long)a.hi < (long long)b.hi : a.lo < b.lo) : ult(a, b); }
	friend bool operator>(W a, W b) { return b < a; }
	friend bool operator<=(W a, W b) { return !(b < a); }
	friend bool operator>=(W a, W b) { return !(a < b); }
	friend bool operator!(W a) { return !(a.lo || a.hi); }
	friend W operator/(W a, W b) {
		W q, r;
		W ma = a.mag(), mb = b.mag();
		udivmod(ma.lo, ma.hi, mb.lo, mb.hi, q, r);
		return a.neg() != b.neg() ? -q : q;
	}
	friend W operator%(W a, W b) {
		W q, r;
		W ma = a.mag(), mb = b.mag();
		udivmod(ma.lo, ma.hi, mb.lo, mb.hi, q, r);
		return a.neg() ? -r : r;
	}
	static void udivmod(u64 nlo, u64 nhi, u64 dlo, u64 dhi, W &q, W &r) { // unsigned long division; d != 0
		q = W();
		r = W();
		if (nhi == 0 && dhi == 0) { q.lo = nlo / dlo; r.lo = nlo % dlo; return; }
		for (int i = 127; i >= 0; i--) {
			r = r << 1;
			r.lo |= (i >= 64 ? (nhi >> (i - 64)) : (nlo >> i)) & 1;
			if (r.hi > dhi || (r.hi == dhi && r.lo >= dlo)) {
				r = make(r.lo - dlo, r.hi - dhi - (r.lo < dlo));
				if (i >= 64) q.hi |= 1ULL << (i - 64); else q.lo |= 1ULL << i;
			}
		}
	}
	W &operator+=(W b) { return *this = *this + b; }
	W &operator-=(W b) { return *this = *this - b; }
	W &operator*=(W b) { return *this = *this * b; }
	W &operator/=(W b) { return *this = *this / b; }
	W &operator%=(W b) { return *this = *this % b; }
	W &operator&=(W b) { return *this = *this & b; }
	W &operator|=(W b) { return *this = *this | b; }
	W &operator^=(W b) { return *this = *this ^ b; }
	W &operator<<=(int n) { return *this = *this << n; }
	W &operator>>=(int n) { return *this = *this >> n; }
	W &operator++() { return *this += W(1); }
	W &operator--() { return *this -= W(1); }
	W operator++(int) { W t = *this; ++*this; return t; }
	W operator--(int) { W t = *this; --*this; return t; }
	template <bool S2> static W from(const W<S2> &o) { return make(o.lo, o.hi); }
};
} // namespace ylang_i128
typedef ylang_i128::W<true> y_i128;
typedef ylang_i128::W<false> y_u128;
// true when a * b does not fit 128 bits signed; *r gets the wrapped product
inline bool y128_mul_overflow(y_i128 a, y_i128 b, y_i128 *r) {
	y_u128 ua = y_u128::from(a.mag()), ub = y_u128::from(b.mag());
	unsigned long long h0, t1, t2;
	unsigned long long lo = ylang_i128::mul64(ua.lo, ub.lo, h0);
	unsigned long long x = ylang_i128::mul64(ua.hi, ub.lo, t1), y = ylang_i128::mul64(ua.lo, ub.hi, t2);
	bool ovf = (ua.hi && ub.hi) || t1 || t2;
	unsigned long long hi = h0 + x;
	ovf |= hi < h0;
	unsigned long long hi2 = hi + y;
	ovf |= hi2 < hi;
	bool n = a.neg() != b.neg();
	if (hi2 >> 63 && !(n && hi2 == (1ULL << 63) && lo == 0)) ovf = true;
	y_i128 res = y_i128::from(y_u128::make(lo, hi2));
	*r = n ? -res : res;
	return ovf;
}
#else
typedef __int128 y_i128;
typedef unsigned __int128 y_u128;
template <class A, class B, class R> inline bool y128_mul_overflow(A a, B b, R *r) { return __builtin_mul_overflow(a, b, r); }
#endif
