// Extra built-in functions (sorted, zip, chr, ...) and extra Math functions.
#include "methods_ext.hpp"
#include "ylang/stdlib_args.hpp"
#include <numeric>
#include "ylang/lib_typed.hpp"

using Args = const vector<Value> &;
static Value normBig(const Value &v) { // a BigInt that fits comfortably in an int becomes an int again
	if (v.type != ValueType::BIGINT)
		return v;
	long long small;
	return static_cast<BigIntObject *>(v.ref.get())->fitsInt64(small) ? Value::Int(small) : v;
}
static vector<Value> seqArg(Args a, size_t i, const char *fn, int l, int c) {
	vector<Value> out;
	if (!iterToVec(a[i], out))
		throw TypeError(string(fn) + "() needs an iterable (list, tuple, set, range, string), got " + nativeTypeName(a[i]), l, c);
	return out;
}
static double num(const Value &v, const char *fn, int l, int c) {
	if (!isNum(v))
		throw TypeError(string(fn) + "() needs a number, got " + nativeTypeName(v), l, c);
	return v.asFloat();
}
static Value clampValue(Args a, const char *fn, int l, int c) {
	auto less = [](const Value &x, const Value &y) { return EvaluateConstBinary(TokenType::LT, x, y).bVal; }; // whole numbers exactly, also above 2**53
	if (less(a[2], a[1]))
		throw ValueError(string(fn) + "() needs lo <= hi, got " + valueToString(a[1]) + " and " + valueToString(a[2]), l, c);
	return less(a[0], a[1]) ? a[1] : less(a[2], a[0]) ? a[2] : a[0];
}
Value floorToInt(double q); // vm_ops.cpp: an int, a BigInt beyond 64 bits
Value roundHalfAway(double v, long long digits, bool given, int l, int c) { // not static: the strict native runtime calls it (N9) // digits given and >= 0: a float, else an int
	if (!std::isfinite(v))
		throw ValueError("round() needs a finite number", l, c);
	if (given && digits >= 0) {
		double p = std::pow(10.0, (double)std::min<long long>(digits, 300)), scaled = v * p;
		return Value::Float(std::fabs(scaled) < 4503599627370496.0 ? std::round(scaled) / p : v); // from 2**52 on there is nothing after the point to round (and v * p can overflow)
	}
	double p = std::pow(10.0, (double)std::min<long long>(std::max<long long>(-digits, 0), 300));
	double r = std::round(v / p) * p;
	if (std::fabs(r) < 9.2e18) return Value::Int((long long)r);
	return given ? Value::Float(r) : floorToInt(r); // round(x) is an int whatever the size (the strict checker's type for it); round(x, -n) may stay a float
}
static Value floorDivMod(const Value &a, const Value &b, int l, int c) {
	if (a.type == ValueType::INT && b.type == ValueType::INT) {
		if (b.iVal == 0)
			throw DivisionByZeroError("divmod() by zero", l, c);
		if (a.iVal == LLONG_MIN && b.iVal == -1)
			return Value::Tuple({BigIntObject::sub(Value::Int(0), a), Value::Int(0)});
		long long q = a.iVal / b.iVal, r = a.iVal % b.iVal;
		if (r != 0 && ((r < 0) != (b.iVal < 0))) {
			q--;
			r += b.iVal;
		}
		return Value::Tuple({Value::Int(q), Value::Int(r)});
	}
	if ((a.type == ValueType::BIGINT || b.type == ValueType::BIGINT) && a.type != ValueType::FLOAT && b.type != ValueType::FLOAT) {
		if (b.type == ValueType::INT && b.iVal == 0)
			throw DivisionByZeroError("divmod() by zero", l, c);
		return Value::Tuple({EvaluateConstBinary(TokenType::FLOOR_DIV, a, b), EvaluateConstBinary(TokenType::MOD, a, b)});
	}
	double x = a.asFloat(), y = b.asFloat();
	if (y == 0)
		throw DivisionByZeroError("divmod() by zero", l, c);
	double q = std::floor(x / y);
	return Value::Tuple({Value::Float(q), Value::Float(x - q * y)});
}

void registerExtBuiltins(Interpreter &in) {
	auto def = [&](const char *name, const char *spec, NativeFunc f) {
		in.env->set(name, Value::Native(guardNative(name, spec, f)), false);
	};
	auto lessFn = [&in](const Value &x, const Value &y) {
		auto mRes = [&in](MethodCallExpr *e) { return in.Resolve_methods(e); };
		auto iRes = [&in](std::string lib, std::vector<std::string> sym, std::shared_ptr<Env> te) { in.resolveImport(lib, sym, te); };
		return lessValue(x, y, in.env, mRes, iRes);
	};
	def("sorted", "items:a, ?reverse:b", [lessFn](Args a, int l, int c) {
		auto v = seqArg(a, 0, "sorted", l, c);
		if (a.size() > 1 && a[1].asBool())
			stableSort(v, [&](const Value &p, const Value &q) { return lessFn(q, p); }); // descending and stable: equal elements keep their order
		else
			stableSort(v, lessFn);
		return Value::List(v);
	});
	def("reversed", "items:a", [](Args a, int l, int c) {
		auto v = seqArg(a, 0, "reversed", l, c);
		std::reverse(v.begin(), v.end());
		return Value::List(v);
	});
	def("enumerate", "items:a, ?start:i", [](Args a, int l, int c) {
		auto v = seqArg(a, 0, "enumerate", l, c);
		long long i = a.size() > 1 ? a[1].iVal : 0;
		vector<Value> out;
		const bool cc = a[0].isConst || a[0].frozen; // objects of a const list stay const in the pairs (27 Dec 2026)
		for (auto &e : v) {
			Value el = e;
			if (el.type == ValueType::INSTANCE && (cc || el.isConst))
				el.frozen = true;
			out.push_back(Value::Tuple({Value::Int(i++), el}));
		}
		return Value::List(out);
	});
	in.env->set("zip", Value::Native([](Args a, int l, int c) {
		if (a.empty())
			throw MissingArgumentError("zip() needs at least one iterable", l, c);
		vector<vector<Value>> cols;
		size_t n = SIZE_MAX;
		for (size_t i = 0; i < a.size(); i++) {
			cols.push_back(seqArg(a, i, "zip", l, c));
			n = std::min(n, cols.back().size());
		}
		vector<Value> out;
		for (size_t i = 0; i < n; i++) {
			vector<Value> row;
			for (size_t k = 0; k < cols.size(); k++) {
				Value el = cols[k][i];
				if (el.type == ValueType::INSTANCE && (a[k].isConst || a[k].frozen || el.isConst))
					el.frozen = true; // objects of a const list stay const
				row.push_back(el);
			}
			out.push_back(Value::Tuple(row));
		}
		return Value::List(out);
	}),
		false);
	def("any", "items:a", [](Args a, int l, int c) {
		for (auto &e : seqArg(a, 0, "any", l, c))
			if (e.isTruthy())
				return Value::Bool(true);
		return Value::Bool(false);
	});
	def("all", "items:a", [](Args a, int l, int c) {
		for (auto &e : seqArg(a, 0, "all", l, c))
			if (!e.isTruthy())
				return Value::Bool(false);
		return Value::Bool(true);
	});
	def("abs", "x:a", [](Args a, int l, int c) {
		const Value &v = a[0];
		if (v.type == ValueType::FLOAT)
			return Value::Float(std::fabs(v.fVal));
		if (v.type == ValueType::INT)
			return v.iVal >= 0 ? v : v.iVal == LLONG_MIN ? BigIntObject::sub(Value::Int(0), v) : Value::Int(-v.iVal);
		if (v.type == ValueType::BIGINT)
			return static_cast<BigIntObject *>(v.ref.get())->isNegative ? BigIntObject::sub(Value::Int(0), v) : v;
		if (v.type == ValueType::BOOL) // a bool is the number 0 / 1 in arithmetic
			return Value::Int(v.bVal ? 1 : 0);
		throw TypeError("abs() needs a number, got " + nativeTypeName(v), l, c);
	});
	def("round", "x:a, ?digits:i", [](Args a, int l, int c) {
		num(a[0], "round", l, c);
		if ((a[0].type == ValueType::INT || a[0].type == ValueType::BIGINT) && a.size() > 1 && a[1].iVal < 0) // round(1234, -2) is 1200, half away from zero
			return roundIntDigits(a[0], a[1].iVal == LLONG_MIN ? LLONG_MAX : -a[1].iVal);
		if (a[0].type != ValueType::FLOAT)
			return a[0];
		return roundHalfAway(a[0].fVal, a.size() > 1 ? a[1].iVal : 0, a.size() > 1, l, c);
	});
	def("chr", "code:i", [](Args a, int l, int c) {
		long long n = a[0].iVal;
		if (n < 0 || n > 0x10FFFF || (n >= 0xD800 && n < 0xE000))
			throw ValueError("chr() needs a code point between 0 and 1114111 (not a surrogate), got " + std::to_string(n), l, c);
		string s;
		if (n < 0x80)
			s += (char)n;
		else if (n < 0x800) {
			s += (char)(0xC0 | n >> 6);
			s += (char)(0x80 | (n & 0x3F));
		} else if (n < 0x10000) {
			s += (char)(0xE0 | n >> 12);
			s += (char)(0x80 | ((n >> 6) & 0x3F));
			s += (char)(0x80 | (n & 0x3F));
		} else {
			s += (char)(0xF0 | n >> 18);
			s += (char)(0x80 | ((n >> 12) & 0x3F));
			s += (char)(0x80 | ((n >> 6) & 0x3F));
			s += (char)(0x80 | (n & 0x3F));
		}
		return Value::String(s);
	});
	def("ord", "ch:s", [](Args a, int l, int c) {
		const string &s = a[0].asString();
		unsigned char b = s.empty() ? 0 : s[0];
		size_t len = b < 0x80 ? 1 : b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : b >= 0xC0 ? 2 : 1;
		if (s.empty() || s.size() != len)
			throw ValueError("ord() needs a string of exactly one character, got " + std::to_string(s.size()) + " bytes", l, c);
		long long cp = len == 1 ? b : b & (0xFF >> (len + 1));
		for (size_t i = 1; i < len; i++)
			cp = cp << 6 | (s[i] & 0x3F);
		return Value::Int(cp);
	});
	def("divmod", "a:n, b:n", [](Args a, int l, int c) { return floorDivMod(a[0], a[1], l, c); });
	def("repr", "x:a", [](Args a, int, int) { return Value::String(reprOf(a[0])); });
	def("clamp", "x:n, lo:n, hi:n", [](Args a, int l, int c) { return clampValue(a, "clamp", l, c); });
}

// ---------------- Math ----------------
static vector<double> numList(Args a, const char *fn, int l, int c) {
	vector<double> out;
	for (auto &e : seqArg(a, 0, fn, l, c))
		out.push_back(num(e, fn, l, c));
	if (out.empty())
		throw EmptyContainerError(string(fn) + "() needs at least one number", l, c);
	return out;
}
void registerMathExt(const std::function<void(string, NativeFunc, const char *)> &define, const std::function<void(string, Value)> &defineValue) {
	defineValue("TAU", Value::Float(6.283185307179586));
	defineValue("INF", Value::Float(INFINITY));
	defineValue("NAN", Value::Float(NAN));
	auto intArg = [](const Value &v, const char *fn, const char *what, int l, int c) -> long long {
		if (v.type != ValueType::INT)
			throw TypeError(string(fn) + "() needs an int for '" + what + "', got " + nativeTypeName(v), l, c);
		return v.iVal;
	};
	// |x| as a value: 2**63 needs a BigInt
	auto fromU = [](unsigned long long u) -> Value {
		if (u <= (unsigned long long)LLONG_MAX)
			return Value::Int((long long)u);
		return Value::BigInt(std::vector<uint32_t>{(uint32_t)u, (uint32_t)(u >> 32)}, false);
	};
	auto absU = [](long long x) -> unsigned long long { return x < 0 ? 0ULL - (unsigned long long)x : (unsigned long long)x; };
	auto gcdU = [](unsigned long long x, unsigned long long y) {
		while (y) {
			unsigned long long t = x % y;
			x = y;
			y = t;
		}
		return x;
	};
	// bigint path: both args int or bigint, at least one bigint (ints keep the unsigned fast path)
	auto isIB = [](const Value &v) { return v.type == ValueType::INT || v.type == ValueType::BIGINT; };
	auto toBig = [](const Value &v) {
		BigIntObject b = v.type == ValueType::BIGINT ? *static_cast<BigIntObject *>(v.ref.get()) : BigIntObject(v.iVal);
		b.isNegative = false;
		return b;
	};
	auto bigGcd = [=](BigIntObject x, BigIntObject y) {
		BigIntObject zero(0);
		while (!(y == zero)) {
			BigIntObject t = x % y;
			x = y;
			y = t;
		}
		return x;
	};
	auto wrap = [](const BigIntObject &b) { return normBig(Value::BigInt(std::make_shared<BigIntObject>(b))); };
	auto bothIB = [=](Args a, const char *fn, int l, int c) {
		for (int i = 0; i < 2; i++)
			if (!isIB(a[i]))
				throw TypeError(string(fn) + "() needs an int for '" + (i ? "b" : "a") + "', got " + nativeTypeName(a[i]), l, c);
	};
	define("Isqrt", [=](Args a, int l, int c) { // Stdlib 2: floor(sqrt(n)) exactly, for any int that is not a BigInt
		if (a[0].iVal < 0)
			throw ValueError("Math.Isqrt() needs a number that is not negative", l, c);
		unsigned long long n = (unsigned long long)a[0].iVal, r = (unsigned long long)std::sqrt((double)n);
		while (r * r > n) r--;
		while ((r + 1) * (r + 1) <= n) r++;
		return Value::Int((long long)r);
	}, "n:i");
	define("Gcd", [=](Args a, int l, int c) {
		if (a[0].type == ValueType::INT && a[1].type == ValueType::INT)
			return fromU(gcdU(absU(a[0].iVal), absU(a[1].iVal)));
		bothIB(a, "Math.Gcd", l, c);
		return wrap(bigGcd(toBig(a[0]), toBig(a[1])));
	}, "a:a, b:a");
	define("Lcm", [=](Args a, int l, int c) {
		if (a[0].type == ValueType::INT && a[1].type == ValueType::INT) {
			long long x = a[0].iVal, y = a[1].iVal;
			if (!x || !y)
				return Value::Int(0);
			unsigned long long ux = absU(x), uy = absU(y);
			return numMul(fromU(ux / gcdU(ux, uy)), fromU(uy));
		}
		bothIB(a, "Math.Lcm", l, c);
		BigIntObject x = toBig(a[0]), y = toBig(a[1]), zero(0);
		if (x == zero || y == zero)
			return Value::Int(0);
		return wrap(x / bigGcd(x, y) * y);
	}, "a:a, b:a");
	define("Factorial", [=](Args a, int l, int c) {
		if (a[0].type == ValueType::BIGINT)
			throw ValueError("Math.Factorial() needs 0 <= n <= 20000, got " + valueToString(a[0]), l, c);
		long long n = intArg(a[0], "Math.Factorial", "n", l, c);
		if (n < 0 || n > 20000)
			throw ValueError("Math.Factorial() needs 0 <= n <= 20000, got " + std::to_string(n), l, c);
		return numFactorial(n);
	}, "n:a");
	define("IsPrime", [=](Args a, int l, int c) { long long n = intArg(a[0], "Math.IsPrime", "n", l, c); return Value::Bool(ylt::IsPrime(n)); }, "n:a");
	define("Clamp", [](Args a, int l, int c) {
		if (a[0].type == ValueType::INT && a[1].type == ValueType::INT && a[2].type == ValueType::INT)
			return Value::Int(ylt::ClampI(a[0].iVal, a[1].iVal, a[2].iVal, l, c));
		if (a[0].type == ValueType::FLOAT && a[1].type == ValueType::FLOAT && a[2].type == ValueType::FLOAT)
			return Value::Float(ylt::ClampF(a[0].fVal, a[1].fVal, a[2].fVal, l, c));
		return clampValue(a, "Math.Clamp", l, c);
	}, "x:n, lo:n, hi:n");
	define("Lerp", [](Args a, int, int) { return Value::Float(ylt::Lerp(a[0].asFloat(), a[1].asFloat(), a[2].asFloat())); }, "a:n, b:n, t:n");
	define("Hypot", [](Args a, int, int) { return Value::Float(std::hypot(a[0].asFloat(), a[1].asFloat())); }, "x:n, y:n");
	define("Exp", [](Args a, int, int) { return Value::Float(std::exp(a[0].asFloat())); }, "x:n");
	define("Sign", [](Args a, int, int) { double v = a[0].asFloat(); return Value::Int(v > 0 ? 1 : v < 0 ? -1 : 0); }, "x:n");
	define("Trunc", [](Args a, int l, int c) {
		if (a[0].type == ValueType::INT || a[0].type == ValueType::BIGINT)
			return a[0];
		double v = a[0].fVal;
		if (!std::isfinite(v))
			throw ValueError("Math.Trunc() needs a finite number", l, c);
		return bigFromDouble(std::trunc(v));
	}, "x:n");
	define("Fib", [=](Args a, int l, int c) {
		if (a[0].type == ValueType::BIGINT)
			throw ValueError("Math.Fib() needs 0 <= n <= 100000, got " + valueToString(a[0]), l, c);
		long long n = intArg(a[0], "Math.Fib", "n", l, c);
		if (n < 0 || n > 100000)
			throw ValueError("Math.Fib() needs 0 <= n <= 100000, got " + std::to_string(n), l, c);
		Value p = Value::Int(0), q = Value::Int(1);
		for (long long i = 0; i < n; i++) {
			Value t = numAdd(p, q);
			p = q;
			q = t;
		}
		return p;
	}, "n:a");
	auto comb = [=](Args a, bool perm, const char *fn, int l, int c) {
		long long n = intArg(a[0], fn, "n", l, c), k = intArg(a[1], fn, "k", l, c);
		if (n < 0 || k < 0)
			throw ValueError(string(fn) + "() needs n >= 0 and k >= 0, got " + std::to_string(n) + " and " + std::to_string(k), l, c);
		if (k > n)
			return Value::Int(0);
		if (!perm)
			k = std::min(k, n - k);
		if (k > 20000)
			throw ValueError(string(fn) + "() needs k <= 20000", l, c);
		Value r = Value::Int(1);
		for (long long i = 1; i <= k; i++) {
			r = numMul(r, Value::Int(perm ? n - k + i : n - k + i));
			if (!perm)
				r = normBig(BigIntObject::div(r, Value::Int(i)));
			r = normBig(r);
		}
		return r;
	};
	define("Comb", [=](Args a, int l, int c) { return comb(a, false, "Math.Comb", l, c); }, "n:a, k:a");
	define("Perm", [=](Args a, int l, int c) { return comb(a, true, "Math.Perm", l, c); }, "n:a, k:a");
	define("Mean", [](Args a, int l, int c) { auto v = numList(a, "Math.Mean", l, c); return Value::Float(std::accumulate(v.begin(), v.end(), 0.0) / v.size()); }, "values:a");
	define("Median", [](Args a, int l, int c) {
		auto v = numList(a, "Math.Median", l, c);
		std::sort(v.begin(), v.end());
		size_t h = v.size() / 2;
		return Value::Float(v.size() % 2 ? v[h] : (v[h - 1] + v[h]) / 2);
	}, "values:a");
	auto variance = [](Args a, const char *fn, int l, int c) {
		auto v = numList(a, fn, l, c);
		double mean = std::accumulate(v.begin(), v.end(), 0.0) / v.size(), s = 0;
		for (double d : v)
			s += (d - mean) * (d - mean);
		return s / v.size();
	};
	define("Variance", [=](Args a, int l, int c) { return Value::Float(variance(a, "Math.Variance", l, c)); }, "values:a");
	define("StdDev", [=](Args a, int l, int c) { return Value::Float(std::sqrt(variance(a, "Math.StdDev", l, c))); }, "values:a");
	define("Product", [](Args a, int l, int c) {
		Value acc = emptyFloatSeq(a[0]) ? Value::Float(1.0) : Value::Int(1);
		for (auto &e : seqArg(a, 0, "Math.Product", l, c)) {
			num(e, "Math.Product", l, c);
			acc = numMul(acc, e);
		}
		return acc;
	}, "values:a");
}
