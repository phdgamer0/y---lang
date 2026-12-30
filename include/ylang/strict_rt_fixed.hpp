#pragma once
#include "msvc_compat.hpp" // the GCC builtins used below
#include "ylang/strict_rt_bridge.hpp"
#include <cfloat>
#include "ylang/fixed_kinds.hpp"
namespace ys {
// ---------------------------------------------------------------------------------------------------- fixed-width numbers (docs/strict-mode-log-fixed.md)
// int8_t .. uint64_t (`int64_t` / `uint64_t` for the 64-bit kinds), float, double. Every operation is the VM's (src/fixed.cpp): a result that does not fit raises OverflowError
// with the VM's text. Overflow is detected with the compiler builtins (never by letting a signed value wrap). `YS_FX_RELEASE` (a `--release` build): the same operations wrap, as the VM's do.
namespace fx {
// `ptr` (docs/ffi.md): an address held as a number nobody may do arithmetic on; only === / !== and printing
struct Ptr {
	uintptr_t v = 0;
	Ptr() = default;
	constexpr explicit Ptr(uintptr_t x) : v(x) {}
	bool operator==(const Ptr &o) const { return v == o.v; }
	bool operator!=(const Ptr &o) const { return v != o.v; }
};
inline std::string fmt_ptr(Ptr p) {
	char b[40];
	std::snprintf(b, sizeof b, "ptr(0x%llx)", (unsigned long long)p.v);
	return b;
}
template <class T> struct kd;
template <> struct kd<Ptr> { static constexpr uint8_t v = FW_PTR; };
template <> struct kd<int8_t> { static constexpr uint8_t v = FW_I8; };
template <> struct kd<int16_t> { static constexpr uint8_t v = FW_I16; };
template <> struct kd<int32_t> { static constexpr uint8_t v = FW_I32; };
template <> struct kd<int64_t> { static constexpr uint8_t v = FW_I64; };
template <> struct kd<uint8_t> { static constexpr uint8_t v = FW_U8; };
template <> struct kd<uint16_t> { static constexpr uint8_t v = FW_U16; };
template <> struct kd<uint32_t> { static constexpr uint8_t v = FW_U32; };
template <> struct kd<uint64_t> { static constexpr uint8_t v = FW_U64; };
template <> struct kd<float> { static constexpr uint8_t v = FW_F32; };
template <> struct kd<double> { static constexpr uint8_t v = FW_F64; };
template <class T> constexpr bool isf = std::is_floating_point<T>::value;
std::string fmt_f32(float x);
inline std::string fmt_f64(double x) { return fmt_f(x); }
template <class T> inline std::string sh(T v) { if constexpr (isf<T>) return fmt_f((double)v); else return fwI128ToString((y_i128)v); }
template <class T> inline std::string fmt(T v) { if constexpr (std::is_same_v<T, Ptr>) return fmt_ptr(v); else if constexpr (std::is_same_v<T, float>) return fmt_f32(v); else if constexpr (std::is_same_v<T, double>) return fmt_f64(v); else return sh(v); }
template <class T> [[noreturn]] inline void ovf(const char *op, T a, T b, int l, int c) { raise("OverflowError", fwArithOverflowMsg(kd<T>::v, op, sh(a), sh(b)), l, c); }
template <class T> [[noreturn]] inline void ovf128(uint8_t k, const char *op, T a, T b, int l, int c) { raise("OverflowError", fwArithOverflowMsg(k, op, sh(a), sh(b)), l, c); }
template <class T> inline T wrap128(y_i128 r) { return (T)(typename std::make_unsigned<T>::type)(y_u128)r; }
#ifdef YS_FX_RELEASE
#define YS_FX_OVF(...) ((void)0)
#else
#define YS_FX_OVF(...) __VA_ARGS__
#endif
template <class T> inline T add(T a, T b, int l, int c) {
	if constexpr (isf<T>) return a + b;
	else { T r; if (__builtin_expect(__builtin_add_overflow(a, b, &r), 0)) YS_FX_OVF(ovf("+", a, b, l, c)); return r; }
}
template <class T> inline T sub(T a, T b, int l, int c) {
	if constexpr (isf<T>) return a - b;
	else { T r; if (__builtin_expect(__builtin_sub_overflow(a, b, &r), 0)) YS_FX_OVF(ovf("-", a, b, l, c)); return r; }
}
template <class T> inline T mul(T a, T b, int l, int c) {
	if constexpr (isf<T>) return a * b;
	else { T r; if (__builtin_expect(__builtin_mul_overflow(a, b, &r), 0)) YS_FX_OVF(ovf("*", a, b, l, c)); return r; }
}
template <class T> inline T neg(T a, int l, int c) { // signed kinds and floats (the checker refuses an unsigned one)
	if constexpr (isf<T>) return -a;
	else { T r; if (__builtin_expect(__builtin_sub_overflow((T)0, a, &r), 0)) YS_FX_OVF(raise("OverflowError", fwNegOverflowMsg(kd<T>::v, sh(a)), l, c)); return r; }
}
template <class T> inline double divf(T a, T b, int l, int c) { // `/` is a float64
	if ((double)b == 0.0) raise_zero_div(l, c);
	return (double)a / (double)b;
}
template <class T> inline int64_t fdiv(T a, T b, int l, int c) { // `//` of two ints is an int64
	if (b == 0) raise_zero_div(l, c);
	if constexpr (std::is_unsigned_v<T>) {
		const uint64_t r = (uint64_t)a / b;
		if (r > (uint64_t)INT64_MAX) YS_FX_OVF(ovf128(FW_I64, "//", a, b, l, c));
		return (int64_t)r;
	} else {
		const int64_t p = a, q = b;
		if (q == -1) {
			if (p == INT64_MIN) { YS_FX_OVF(ovf128(FW_I64, "//", a, b, l, c)); return p; }
			return -p;
		}
		return p / q - (p % q != 0 && (p < 0) != (q < 0));
	}
}
template <class T> inline T mod(T a, T b, int l, int c) {
	if constexpr (isf<T>) {
		if ((double)b == 0.0) raise_zero_mod(l, c);
		double p = (double)a, q = (double)b, r = __builtin_fmod(p, q);
		return (T)((r != 0 && ((r < 0) != (q < 0))) ? r + q : r);
	} else {
		if (b == 0) raise_zero_mod(l, c);
		if constexpr (std::is_unsigned_v<T>) return (T)(a % b);
		else {
			if (b == -1) return 0; // the smallest value % -1 traps in C++
			const T r = (T)(a % b);
			return r != 0 && (r < 0) != (b < 0) ? (T)(r + b) : r;
		}
	}
}
template <class T> inline T pw(T a, T b, int l, int c) { // floats, unsigned ints (and signed ints whose exponent the emitter knows is not negative)
	if constexpr (isf<T>) {
		if ((double)a == 0.0 && (double)b < 0) raise("DivisionByZeroError", "Division by zero: 0 cannot be raised to a negative power", l, c);
		return (T)__builtin_pow((double)a, (double)b);
	} else {
		y_i128 base = a, e = b, r = 1;
		bool bad = false;
		while (e) {
			if ((e & 1) && y128_mul_overflow(r, base, &r)) { bad = true; break; }
			e >>= 1;
			if (e && y128_mul_overflow(base, base, &base)) { bad = true; break; }
		}
		if (bad) {
			r = (y_i128)1 << 126;
#ifdef YS_FX_RELEASE
			y_u128 acc = 1, bs = (y_u128)(y_i128)a; // the low bits of the true power
			for (y_i128 ee = b; ee; ee >>= 1) { if (ee & 1) acc *= bs; bs *= bs; }
			r = (y_i128)acc;
#endif
		}
		if (!fwFits(kd<T>::v, r)) { YS_FX_OVF(ovf("**", a, b, l, c)); return wrap128<T>(r); }
		return (T)r;
	}
}
template <class T> inline T shl(T a, T b, int l, int c) {
	if (b < 0) raise("ValueError", "Negative shift count", l, c);
	const bool in = (uint64_t)b < sizeof(T) * 8;
	const T r = in ? (T)((uint64_t)a << b) : (T)0; // the low bits
	if (in ? (T)(r >> b) != a : a != 0) YS_FX_OVF(ovf("<<", a, b, l, c));
	return r;
}
template <class T> inline T shr(T a, T b, int l, int c) {
	if (b < 0) raise("ValueError", "Negative shift count", l, c);
	return (T)((uint64_t)b < sizeof(T) * 8 ? a >> b : a < 0 ? -1 : 0);
}
template <class T> inline T band(T a, T b) { return (T)(a & b); }
template <class T> inline T bor(T a, T b) { return (T)(a | b); }
template <class T> inline T bxor(T a, T b) { return (T)(a ^ b); }
template <class T> inline T bnot(T a) { return (T)~a; }
// ordering across kinds: exact (two ints of any kinds compare as 128-bit integers)
template <class A, class B> inline bool lt(A a, B b) { if constexpr (isf<A> || isf<B>) return (double)a < (double)b; else return (y_i128)a < (y_i128)b; }
template <class A, class B> inline bool le(A a, B b) { if constexpr (isf<A> || isf<B>) return (double)a <= (double)b; else return (y_i128)a <= (y_i128)b; }
// the explicit conversion `uint8(x)` / `float32(x)` from a fixed-width number, an int or a bool; a float or a float kind source is `S` = double / float
template <class T, class S> inline T ctor(S v, int l, int c) {
	if constexpr (isf<T>) {
		double d = (double)v;
		if constexpr (std::is_same_v<T, float>) if (__builtin_isfinite(d) && __builtin_fabs(d) > (double)FLT_MAX) raise("OverflowError", fwCtorOverflowMsg(FW_F32, fmt_f(d)), l, c);
		return (T)d;
	} else if constexpr (isf<S>) {
		double d = (double)v;
		if (__builtin_isnan(d)) raise("ValueError", std::string("Cannot convert nan to ") + fwName(kd<T>::v), l, c);
		if (__builtin_isinf(d) || __builtin_fabs(d) >= 1.7e38) raise("OverflowError", fwCtorOverflowMsg(kd<T>::v, fmt_f(d)), l, c);
		y_i128 i = (y_i128)d;
		if (!fwFits(kd<T>::v, i)) raise("OverflowError", fwCtorOverflowMsg(kd<T>::v, fmt_f(d)), l, c);
		return (T)i;
	} else {
		y_i128 i = v;
		if (!fwFits(kd<T>::v, i)) raise("OverflowError", fwCtorOverflowMsg(kd<T>::v, fwI128ToString(i)), l, c);
		return (T)i;
	}
}
inline I u64_to_I(uint64_t v) { return v <= (uint64_t)INT64_MAX ? mk((i64)v) : big_lit(std::to_string(v).c_str()); }
inline i64 u64_int(uint64_t v, int line, int col) { return __builtin_expect(v <= (uint64_t)INT64_MAX, 1) ? (i64)v : int_of(u64_to_I(v), line, col).v; } // int(u): OverflowError past int64
// the Rust-style methods: a op b in exact arithmetic, then wrapped / clamped / flagged
template <class T> struct Arith { T wrap, sat; bool over; };
template <class T> inline Arith<T> arith(char op, T a, T b) {
	y_i128 x = a, y = b, r = 0, wr = 0;
	bool haveWrap = false;
	switch (op) {
	case '+': r = x + y; break;
	case '-': r = x - y; break;
	case '*': if (y128_mul_overflow(x, y, &r)) { r = (y_i128)1 << 126; wr = (y_i128)((y_u128)x * (y_u128)y); haveWrap = true; } break; // the low bits of the true product
	case 'n': r = -x; break;
	default: break;
	}
	Arith<T> o;
	o.over = !fwFits(kd<T>::v, r);
	o.wrap = wrap128<T>(haveWrap ? wr : r);
	o.sat = (T)(r < fwMin(kd<T>::v) ? fwMin(kd<T>::v) : r > fwMax(kd<T>::v) ? fwMax(kd<T>::v) : r);
	return o;
}
template <class T, class C> inline Arith<T> arith_shl(T a, C n, int l, int c) { // the count is any non-negative int: reduced modulo the width
	y_i128 cnt = n;
	if (cnt < 0) raise("ValueError", "Negative shift count", l, c);
	if (cnt > 4096) cnt = 4096;
	int bits = fwBits(kd<T>::v);
	unsigned sh2 = (unsigned)(cnt % bits);
	Arith<T> o;
	o.wrap = wrap128<T>((y_i128)((y_u128)(y_i128)a << sh2));
	o.sat = o.wrap;
	o.over = cnt >= bits;
	return o;
}
// a fixed-width number as the VM's Value (a library call), and back
V vfx(uint8_t kind, int64_t bits);
V vfxf(uint8_t kind, double d);
int64_t as_fx_bits(const V &v);
double as_fx_d(const V &v);
template <class T> inline V to_v(T x) { if constexpr (std::is_same_v<T, Ptr>) return vfx(FW_PTR, (int64_t)x.v); else if constexpr (isf<T>) return vfxf(kd<T>::v, (double)x); else return vfx(kd<T>::v, (int64_t)(uint64_t)(y_u128)(y_i128)x); }
template <class T> inline T from_v(const V &v) { if constexpr (std::is_same_v<T, Ptr>) return Ptr((uintptr_t)as_fx_bits(v)); else if constexpr (isf<T>) return (T)as_fx_d(v); else return (T)as_fx_bits(v); }
// `uint64(x)` of an int that may have grown: a value beyond 64 bits is converted (or refused) by the VM
template <class T> __attribute__((noinline, cold)) inline T from_big(I x, int l, int c) { return from_v<T>(call_func(fwName(kd<T>::v), {V::of(x)}, l, c)); }
template <class T> inline T from_i(I x, int l, int c) { return __builtin_expect(x.b != nullptr, 0) ? from_big<T>(x, l, c) : ctor<T, long long>(x.v, l, c); }
} // namespace fx
#define YS_FX_PRINT(T) inline std::string fmt_x(T v) { return fx::fmt<T>(v); } inline std::string dfmt(T v) { return fx::fmt<T>(v); } inline bool tv(T v) { return v != 0; }
inline std::string fmt_x(fx::Ptr v) { return fx::fmt_ptr(v); }
inline std::string dfmt(fx::Ptr v) { return fx::fmt_ptr(v); }
inline bool tv(fx::Ptr v) { return v.v != 0; }
YS_FX_PRINT(int8_t) YS_FX_PRINT(int16_t) YS_FX_PRINT(int32_t) YS_FX_PRINT(uint8_t) YS_FX_PRINT(uint16_t) YS_FX_PRINT(uint32_t) YS_FX_PRINT(uint64_t) YS_FX_PRINT(float)
#undef YS_FX_PRINT
// a list of fixed-width numbers: std::vector of the C++ type (uint8_t lists hold U8: a vector<unsigned char> is the list[bool] type); int64 / float64 lists are not native
namespace fx {
struct U8 { uint8_t v; U8() = default; constexpr U8(uint8_t x) : v(x) {} constexpr operator uint8_t() const { return v; } };
struct I64 { int64_t v; I64() = default; constexpr I64(int64_t x) : v(x) {} constexpr operator int64_t() const { return v; } }; // list[int64]: its own element type, so it is not the plain int list
struct F64 { double v; F64() = default; constexpr F64(double x) : v(x) {} constexpr operator double() const { return v; } }; // list[float64]: not the plain float list
template <class T> struct elem { using type = T; };
template <> struct elem<uint8_t> { using type = U8; };
template <> struct elem<int64_t> { using type = I64; };
template <> struct elem<double> { using type = F64; };
template <class T> using Elem = typename elem<T>::type;
template <class T> struct base_of { using type = T; };
template <> struct base_of<U8> { using type = uint8_t; };
template <> struct base_of<I64> { using type = int64_t; };
template <> struct base_of<F64> { using type = double; };
template <class T> using base_t = typename base_of<T>::type;
template <class T> constexpr bool is_lx = std::is_same_v<T, int8_t> || std::is_same_v<T, int16_t> || std::is_same_v<T, int32_t> || std::is_same_v<T, U8> || std::is_same_v<T, I64> || std::is_same_v<T, F64> || std::is_same_v<T, uint16_t> || std::is_same_v<T, uint32_t> || std::is_same_v<T, uint64_t> || std::is_same_v<T, float>;
template <class T> inline std::string fmt_list(const std::vector<T> &v) {
	using B = base_t<T>;
	std::string r = "[";
	for (size_t i = 0; i < v.size(); i++) { if (i) r += ", "; r += fmt<B>((B)v[i]); }
	return r + "]";
}
} // namespace fx
} // namespace ys
