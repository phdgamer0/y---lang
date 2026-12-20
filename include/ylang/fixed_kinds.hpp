// Kinds of fixed-width numbers (PROTOTYPE), without any dependency on Value: shared by the parser, the VM and the strict native runtime.
#ifndef YLANG_FIXED_KINDS_HPP
#define YLANG_FIXED_KINDS_HPP
#include <cstdint>
#include "int128.hpp"
#include <string>

enum : uint8_t {
	FW_NONE = 0,
	FW_I8,
	FW_I16,
	FW_I32,
	FW_I64,
	FW_U8,
	FW_U16,
	FW_U32,
	FW_U64,
	FW_F32,
	FW_F64,
	FW_PTR, // FFI: an opaque machine address, stored zero-extended like a uint64; no arithmetic (docs/ffi.md)
	FW_KIND_MASK = 0x0F,
	FW_LITERAL = 0x40, // on a plain INT / FLOAT constant that is an operand written in the source: it adopts a fixed-width partner silently; a variable does not
	FW_PROMOTE = 0x80, // the value was stored under a `T | bigint` type: overflow widens it (8 -> 16 -> 32 -> 64 bits -> bigint) instead of raising
};
inline bool fwIsFloat(uint8_t k) { return k == FW_F32 || k == FW_F64; }
inline bool fwIsSigned(uint8_t k) { return k >= FW_I8 && k <= FW_I64; }
inline int fwBits(uint8_t k) {
	static const int b[] = {0, 8, 16, 32, 64, 8, 16, 32, 64, 32, 64, 64};
	return b[k];
}
inline const char *fwName(uint8_t k) {
	static const char *n[] = {"", "int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64", "float32", "float64", "ptr"};
	return n[k];
}
uint8_t fwFromName(const std::string &name); // "uint8", "byte" (= uint8), ...; FW_NONE when it is not one
inline y_i128 fwMin(uint8_t k) { return fwIsSigned(k) ? -((y_i128)1 << (fwBits(k) - 1)) : 0; }
inline y_i128 fwMax(uint8_t k) { return fwIsSigned(k) ? ((y_i128)1 << (fwBits(k) - 1)) - 1 : (((y_i128)1 << fwBits(k)) - 1); }
inline bool fwFits(uint8_t k, y_i128 v) { return v >= fwMin(k) && v <= fwMax(k); }
std::string fwI128ToString(y_i128 v);
// "does not fit uint8 (0 to 255)" and the arithmetic text: shared with the strict native runtime so both print the same OverflowError
std::string fwRangeText(uint8_t k);
struct BigIntObject;
std::string fwBigToIntMsg(const BigIntObject &b); // OverflowError text of int(x) for a bigint that does not fit 64 bits
std::string fwOverflowDetail(const std::string &type, int width, bool isSigned, const char *op, const std::string &a, const std::string &b); // "" when it has no closed form
std::string fwArithOverflowMsg(uint8_t k, const char *op, const std::string &a, const std::string &b);
std::string fwNegOverflowMsg(uint8_t k, const std::string &a);
std::string fwCtorOverflowMsg(uint8_t k, const std::string &shown);

// `ymm -c --release`: a build without overflow checks, fixed-width results wrap (two's complement) like a Rust release build.
// Set from the .ymc / .yb header when such a file is run; the default (every other run and build) checks and raises OverflowError.
inline bool g_fixedRelease = false;
#endif
