// Fixed-width numbers (PROTOTYPE): int8..int64, uint8..uint64, float32, float64 as inline Values.
// One ValueType (FIXED); the kind lives in Value::fw (low 4 bits), bit 7 is the "may widen" flag (see docs/fixed-width-proto.md).
// Integers sit in Value::iVal (sign-extended for signed kinds, zero-extended for unsigned), floats in fVal (float32 holds a value rounded to float).
#ifndef YLANG_FIXED_HPP
#define YLANG_FIXED_HPP
#include "objects.hpp"
#include "fixed_kinds.hpp"
inline uint8_t fwKind(const Value &v) { return v.fw & FW_KIND_MASK; }
inline y_i128 fixedInt(const Value &v) { return fwIsSigned(fwKind(v)) ? (y_i128)v.iVal : (y_i128)(unsigned long long)v.iVal; }
// VM fast path for two fixed values of one kind (same flags): result into fa when it fits, false otherwise (the slow path raises, widens or mixes)
inline bool fixedFast(char op, Value &fa, const Value &fb) {
	if (fa.type != ValueType::FIXED || fb.type != ValueType::FIXED || fa.fw != fb.fw)
		return false;
	uint8_t k = fa.fw & FW_KIND_MASK;
	if (k == FW_PTR)
		return false; // the slow path refuses arithmetic on a ptr
	if (fwIsFloat(k)) {
		double r = op == '+' ? fa.fVal + fb.fVal : op == '-' ? fa.fVal - fb.fVal : fa.fVal * fb.fVal;
		fa.fVal = k == FW_F32 ? (double)(float)r : r;
		return true;
	}
	y_i128 x = fixedInt(fa), y = fixedInt(fb), r = op == '+' ? x + y : op == '-' ? x - y : x * y; // 64 x 64 bits fits 128
	if (!fwFits(k, r))
		return false;
	fa.iVal = (long long)(unsigned long long)r;
	return true;
}
bool bigToI128(const Value &v, y_i128 &out); // false: more than 38 decimal places
long long fixedWrapBits(uint8_t k, y_i128 r);
struct FixedArith { // the result of `a op b` for an integer kind in each overflow style (checked_/saturating_/wrapping_/overflowing_ methods)
	Value wrap, sat;
	bool over = false;
};
FixedArith fixedArith(char op, const Value &a, const Value &b); // op: + - * n (negate) < (shift left)
Value fixedFromInt128(uint8_t k, y_i128 v, uint8_t flags = 0); // OverflowError when v does not fit (never for float kinds: they round)
Value fixedFromDouble(uint8_t k, double d);							  // float kinds only
// the explicit conversion `uint8(x)` / `float32(x)`: x is a fixed, int, bigint, float or bool (a string is parsed by the caller first)
Value fixedConvert(uint8_t k, const Value &x);
Value fixedToPlain(const Value &v); // INT (BigInt past int64) or FLOAT with the same value
std::string fixedToString(const Value &v);
// unary operators; fixedNegate raises OverflowError for unsigned kinds
Value fixedNegate(const Value &v);
Value fixedBitNot(const Value &v);
// binary operators with at least one FIXED operand. false: not a number pair (a string `+`, a vector ...): the generic code goes on
bool fixedBinary(TokenType op, const Value &a, const Value &b, Value &out);
// a library function called with a fixed-width argument: the arguments go in as plain numbers; abs / round / floor / ceil / trunc / min / max / clamp
// give back the first fixed argument's kind (abs(int8(-128)) raises OverflowError), every other result is int64 / float64
Value fixedAwareCall(const std::string &fn, const std::vector<Value> &args, const NativeFunc &core, int l, int c);
Value fixedResult(const std::string &fn, uint8_t k, const Value &r); // the result policy above, for a method or function `fn` called on / with kind k
void fixedRangeBounds(Value &start, Value &end, Value &step); // a..b with fixed-width bounds: TypeError when the kinds differ, OverflowError when a plain int does not fit
Value floorToInt(double q); // vm_ops.cpp
void printWarning(const LangError &w);
#endif
