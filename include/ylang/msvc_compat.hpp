#pragma once
// Force-included (/FI) for every MSVC translation unit, also the generated C++ of `ymm -t`: gives cl the GCC builtins
// the sources use, so GCC and Clang keep the code exactly as it is. Empty for C: a Visual Studio project forces it on yyjson.c as well.
#if defined(__cplusplus) && defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#include <type_traits>
#include <iso646.h> // `and`, `or`, `not` are keywords only with /permissive-
#include "int128.hpp"
#define __attribute__(x)
#include <string.h>
#define __builtin_strcmp strcmp
#define __builtin_memcpy memcpy
#define __builtin_expect(x, y) (x)
#define __builtin_unreachable() __assume(0)
#define __builtin_frame_address(n) _AddressOfReturnAddress() // only compared against the stack floor
inline int __builtin_clz(unsigned x) { unsigned long i; _BitScanReverse(&i, x); return 31 - (int)i; }
inline int __builtin_clzll(unsigned long long x) { unsigned long i; _BitScanReverse64(&i, x); return 63 - (int)i; }
inline int __builtin_popcountll(unsigned long long x) { return (int)__popcnt64(x); }

namespace ylang_ovf {
template <class A, class B, class R> struct fast64 : std::integral_constant<bool, std::is_same<A, long long>::value && std::is_same<B, long long>::value && std::is_same<R, long long>::value> {};
// any other operand types: compute in 128 bits (exact for operands up to 64 bits), then check the result fits R
template <class A, class B> using wide = typename std::conditional<std::is_unsigned<A>::value && std::is_unsigned<B>::value, y_u128, y_i128>::type;
}
template <class A, class B, class R> bool __builtin_add_overflow(A a, B b, R *r) {
	if constexpr (ylang_ovf::fast64<A, B, R>::value) {
		long long res = (long long)((unsigned long long)a + (unsigned long long)b);
		*r = res;
		return ((a ^ res) & (b ^ res)) < 0;
	} else {
		ylang_ovf::wide<A, B> w = ylang_ovf::wide<A, B>(a) + ylang_ovf::wide<A, B>(b);
		*r = (R)w;
		return !(ylang_ovf::wide<A, B>(*r) == w);
	}
}
template <class A, class B, class R> bool __builtin_sub_overflow(A a, B b, R *r) {
	if constexpr (ylang_ovf::fast64<A, B, R>::value) {
		long long res = (long long)((unsigned long long)a - (unsigned long long)b);
		*r = res;
		return ((a ^ b) & (a ^ res)) < 0;
	} else {
		ylang_ovf::wide<A, B> w = ylang_ovf::wide<A, B>(a) - ylang_ovf::wide<A, B>(b);
		*r = (R)w;
		return !(ylang_ovf::wide<A, B>(*r) == w);
	}
}
template <class A, class B, class R> bool __builtin_mul_overflow(A a, B b, R *r) {
	if constexpr (ylang_ovf::fast64<A, B, R>::value) {
		long long hi;
		*r = _mul128(a, b, &hi);
		return hi != (*r >> 63);
	} else if constexpr (std::is_same<A, y_i128>::value && std::is_same<B, y_i128>::value && std::is_same<R, y_i128>::value) {
		return y128_mul_overflow(a, b, r);
	} else {
		static_assert(sizeof(A) <= 8 && sizeof(B) <= 8, "mul overflow: unsupported operand width");
		ylang_ovf::wide<A, B> w = ylang_ovf::wide<A, B>(a) * ylang_ovf::wide<A, B>(b);
		*r = (R)w;
		return !(ylang_ovf::wide<A, B>(*r) == w);
	}
}
#include <cmath>
#define __builtin_fmod std::fmod
#define __builtin_fabs std::fabs
#define __builtin_isfinite std::isfinite
#define __builtin_isinf std::isinf
#define __builtin_isnan std::isnan
#define __builtin_pow std::pow // strict_rt_core.hpp uses the builtin so GCC and clang need no <cmath> there
#endif
