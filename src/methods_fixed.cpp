// Methods of fixed-width ints: the Rust overflow styles, the same result in every build (a `--release` build only changes `+ - *`).
//   a.wrapping_add(b)    two's-complement wrap        a.checked_add(b)      None on overflow
//   a.saturating_add(b)  clamps to min / max          a.overflowing_add(b)  (wrapped result, did it overflow)
// also sub, mul, neg (no argument) and shl (the count is any non-negative int; checked/overflowing flag a count of at least the width).
#include "methods_ext.hpp"
#include "ylang/fixed.hpp"

static Value kindArg(XCtx &x, size_t i) {
	uint8_t k = fwKind(x.self);
	const Value &a = x.a[i];
	if (a.type == ValueType::FIXED && fwKind(a) == k)
		return a;
	if (a.type == ValueType::INT && fwFits(k, a.iVal))
		return Value::Fixed(k, a.iVal);
	x.fail<TypeError>(x.recv() + " needs a " + fwName(k) + " (or an int that fits), got " + (a.type == ValueType::FIXED ? fwName(fwKind(a)) : typeName(a.type)) + "()");
}
static void needInt(XCtx &x) {
	if (fwIsFloat(fwKind(x.self)))
		x.fail<TypeError>(x.recv() + " needs an integer kind, got " + fwName(fwKind(x.self)));
}
// style: 0 wrapping, 1 checked, 2 saturating, 3 overflowing
template <char OP, int STYLE> static Value arith(XCtx &x) {
	needInt(x);
	FixedArith r;
	if (OP == 'n') {
		x.argc(0, 0);
		r = fixedArith('n', x.self, x.self);
	} else if (OP == '<') {
		x.argc(1, 1);
		const Value &n = x.a[0];
		if (!(n.type == ValueType::INT || (n.type == ValueType::FIXED && !fwIsFloat(fwKind(n)))))
			x.fail<TypeError>(x.recv() + " needs an int count, got " + typeName(n.type) + "()");
		Value cnt = fixedToPlain(n);
		if (cnt.type != ValueType::INT || cnt.iVal < 0)
			x.fail<ValueError>("Negative shift count");
		r = fixedArith('<', x.self, Value::Fixed(fwKind(x.self), cnt.iVal > 4096 ? 4096 : cnt.iVal));
	} else {
		x.argc(1, 1);
		r = fixedArith(OP, x.self, kindArg(x, 0));
	}
	switch (STYLE) {
	case 0: return r.wrap;
	case 1: return r.over ? Value::None() : r.wrap;
	case 2: return r.sat;
	default: return Value::Tuple({r.wrap, Value::Bool(r.over)});
	}
}

const XTable &extFixedTable() {
	static const XTable t = {
		{"wrapping_add", arith<'+', 0>}, {"checked_add", arith<'+', 1>}, {"saturating_add", arith<'+', 2>}, {"overflowing_add", arith<'+', 3>},
		{"wrapping_sub", arith<'-', 0>}, {"checked_sub", arith<'-', 1>}, {"saturating_sub", arith<'-', 2>}, {"overflowing_sub", arith<'-', 3>},
		{"wrapping_mul", arith<'*', 0>}, {"checked_mul", arith<'*', 1>}, {"saturating_mul", arith<'*', 2>}, {"overflowing_mul", arith<'*', 3>},
		{"wrapping_neg", arith<'n', 0>}, {"checked_neg", arith<'n', 1>}, {"saturating_neg", arith<'n', 2>}, {"overflowing_neg", arith<'n', 3>},
		{"wrapping_shl", arith<'<', 0>}, {"checked_shl", arith<'<', 1>}, {"overflowing_shl", arith<'<', 3>},
	};
	return t;
}
