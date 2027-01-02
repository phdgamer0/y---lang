#include "ylang/features.hpp"
#include "ylang/conv_parse.hpp"
#include "ylang/vm.hpp"
#include "objects.hpp"
#include "types.hpp"
#include "methods_ext.hpp"
#include "ylang/type_test.hpp"
#include "ylang/fixed.hpp"
#include "ylang/conc.hpp"
#include "strict_sigs.hpp"
#include <cmath>
#include <cstdio>

#ifdef _WIN32
#include <shellapi.h>
#include <windows.h>
#else
#include <dlfcn.h>
#endif


// f"{value:spec}": [[fill]align][sign][#][0][width][,][.precision][type]
// f32txt: the shortest text of a float32 (the spec has no type and no precision); u64: the value of a uint64 above 2^63 (v is then its bigint)
static string applyFormatSpecImpl(const Value &v, const string &spec, int l, int c, const string *f32txt, const unsigned long long *u64);
string applyFormatSpec(const Value &v, const string &spec, int l, int c) { // not static: the strict native runtime calls it (N9)
	if (v.type == ValueType::FIXED && fwKind(v) != FW_PTR) { // int8 .. uint64, byte, float32, float64: formatted as the int / float with the same value
		uint8_t k = fwKind(v);
		if (fwIsFloat(k)) {
			string txt = k == FW_F32 ? fixedToString(v) : string();
			if (k == FW_F32 && !txt.empty() && txt[0] == '-')
				txt.erase(0, 1);
			return applyFormatSpecImpl(Value::Float(v.fVal), spec, l, c, k == FW_F32 ? &txt : nullptr, nullptr);
		}
		if (!fwIsSigned(k) && (unsigned long long)v.iVal > 9223372036854775807ULL) {
			unsigned long long u = (unsigned long long)v.iVal;
			return applyFormatSpecImpl(fixedToPlain(v), spec, l, c, nullptr, &u);
		}
		return applyFormatSpecImpl(Value::Int(v.iVal), spec, l, c, nullptr, nullptr);
	}
	return applyFormatSpecImpl(v, spec, l, c, nullptr, nullptr);
}
static string applyFormatSpecImpl(const Value &v, const string &spec, int l, int c, const string *f32txt, const unsigned long long *u64) {
	auto bad = [&](const string &why) {
		throw FormatError("Invalid format specifier '" + spec + "': " + why, l, c);
	};
	size_t i = 0, n = spec.size();
	char fill = ' ', align = 0, sign = '-', type = 0;
	bool zero = false, group = false, alt = false;
	int width = 0, prec = -1;
	auto isAlign = [](char ch) { return ch == '<' || ch == '>' || ch == '^' || ch == '='; };
	if (n >= 2 && isAlign(spec[1])) {
		fill = spec[0];
		align = spec[1];
		i = 2;
	} else if (n >= 1 && isAlign(spec[0])) {
		align = spec[0];
		i = 1;
	}
	if (i < n && (spec[i] == '+' || spec[i] == '-' || spec[i] == ' '))
		sign = spec[i++];
	if (i < n && spec[i] == '#') {
		alt = true;
		i++;
	}
	if (i < n && spec[i] == '0') {
		zero = true;
		i++;
	}
	while (i < n && isdigit((unsigned char)spec[i])) { // saturate: more digits must not overflow the int (the size check below rejects it)
		int digit = spec[i++] - '0';
		width = width > 100000000 ? width : width * 10 + digit;
	}
	if (i < n && spec[i] == ',') {
		group = true;
		i++;
	}
	if (i < n && spec[i] == '.') {
		i++;
		if (i >= n || !isdigit((unsigned char)spec[i]))
			bad("a precision needs digits after '.'");
		prec = 0;
		while (i < n && isdigit((unsigned char)spec[i])) {
			int digit = spec[i++] - '0';
			prec = prec > 100000000 ? prec : prec * 10 + digit;
		}
	}
	if (i < n)
		type = spec[i++];
	if (i < n)
		bad(string("unexpected '") + spec[i] + "'");
	if (width > 10000 || prec > 1000)
		bad("width or precision is too large");

	bool isInt = v.type == ValueType::INT || v.type == ValueType::BIGINT;
	bool isFloat = v.type == ValueType::FLOAT;
	string body;
	if (!isInt && !isFloat) { // text (and anything else that prints as text)
		if (type != 0 && type != 's')
			bad(string("format code '") + type + "' needs a number, not " + (v.type == ValueType::STRING ? string("a string") : v.type == ValueType::NONE ? string("None") : string(typeName(v.type)) + "()"));
		if (sign != '-' || group || alt || zero)
			bad("sign, '#', '0' and ',' only apply to numbers");
		body = v.type == ValueType::STRING ? v.asString() : valueToString(v);
		if (prec >= 0 && (size_t)prec < body.size())
			body.resize(prec);
		if (!align)
			align = '<';
	} else {
		bool neg = false;
		string digits, suffix, prefix;
		if (isInt) {
			if (type == 0 || type == 'd' || type == 'x' || type == 'X' || type == 'o' || type == 'b') {
				if (prec >= 0)
					bad("precision is not allowed for integers");
				string txt = v.type == ValueType::INT ? std::to_string(v.asInt()) : valueToString(v);
				neg = !txt.empty() && txt[0] == '-';
				if (neg)
					txt.erase(0, 1);
				if (type == 0 || type == 'd')
					digits = txt;
				else {
					if (v.type != ValueType::INT && !u64)
						bad(string("format code '") + type + "' is not supported for integers this large");
					unsigned long long mag = u64 ? *u64 : v.asInt() < 0 ? 0ULL - (unsigned long long)v.asInt() : (unsigned long long)v.asInt();
					int base = type == 'o' ? 8 : (type == 'b' ? 2 : 16);
					if (mag == 0)
						digits = "0";
					while (mag) {
						int d = (int)(mag % base);
						digits.insert(digits.begin(), (char)(d < 10 ? '0' + d : (type == 'X' ? 'A' : 'a') + d - 10));
						mag /= base;
					}
					if (alt)
						prefix = type == 'o' ? "0o" : (type == 'b' ? "0b" : (type == 'X' ? "0X" : "0x"));
				}
			} else if (type == 'f' || type == 'F' || type == 'e' || type == 'E' || type == 'g' || type == 'G' || type == '%') {
				if (u64)
					return applyFormatSpec(Value::Float((double)*u64), spec, l, c);
				if (v.type != ValueType::INT)
					bad("format code needs a float or a smaller integer");
				return applyFormatSpec(Value::Float((double)v.asInt()), spec, l, c);
			} else
				bad(string("format code '") + type + "' cannot be used with an integer");
		} else {
			double x = v.asFloat();
			if (type == 0 || type == 'f' || type == 'F' || type == 'e' || type == 'E' || type == 'g' || type == 'G' || type == '%') {
				neg = std::signbit(x) && !std::isnan(x);
				double ax = std::fabs(x);
				char buf[1100];
				if (type == 0 && prec < 0) {
					string txt = f32txt ? *f32txt : valueToString(Value::Float(ax));
					digits = txt;
				} else {
					char fc = type == 0 ? 'g' : (type == '%' ? 'f' : type);
					string f = string("%.*") + fc;
					snprintf(buf, sizeof buf, f.c_str(), prec < 0 ? 6 : prec, type == '%' ? ax * 100 : ax);
					digits = buf;
					if (type == '%')
						suffix = "%";
				}
			} else
				bad(string("format code '") + type + "' cannot be used with a float");
		}
		if (group) { // thousands separators in the integer part
			size_t end = digits.find_first_not_of("0123456789");
			if (end == string::npos)
				end = digits.size();
			string ip = digits.substr(0, end), out;
			for (size_t k = 0; k < ip.size(); k++) {
				if (k && (ip.size() - k) % 3 == 0)
					out += ',';
				out += ip[k];
			}
			digits = out + digits.substr(end);
		}
		string sgn = neg ? "-" : (sign == '+' ? "+" : (sign == ' ' ? " " : ""));
		if (zero && !align && !(isFloat && !std::isfinite(v.asFloat()))) { // inf and nan are padded with spaces
			align = '=';
			fill = '0';
		}
		if (!align)
			align = '>';
		size_t len = sgn.size() + prefix.size() + digits.size() + suffix.size();
		if (align == '=' && (size_t)width > len)
			body = sgn + prefix + string(width - len, fill) + digits + suffix;
		else
			body = sgn + prefix + digits + suffix;
		align = align == '=' ? '>' : align;
	}
	if ((size_t)width > body.size()) {
		size_t pad = width - body.size();
		if (align == '<')
			body += string(pad, fill);
		else if (align == '^')
			body = string(pad / 2, fill) + body + string(pad - pad / 2, fill);
		else
			body = string(pad, fill) + body;
	}
	return body;
}

// whole text must be one integer (surrounding blanks allowed): "12abc", "1.9" and "" are not (the rules: include/ylang/conv_parse.hpp, shared with the native runtime)
static bool parseWholeInt(const std::string &text, Value &out) {
	long long v;
	std::string t;
	bool neg = false;
	int r = ycv::parse_int(text, v, &t, &neg);
	if (r == 0)
		return false;
	if (r == 1) {
		out = Value::Int(v);
		return true;
	}
	out = Value::BigInt((neg ? "-" : "") + t);
	return true;
}

static bool parseWholeFloat(const std::string &text, double &out) { return ycv::parse_float(text, out); }

// keyword arguments (`f(a = 1)`) reach natives as pair objects; built-ins take none
static void rejectKeywordArgs(const char *fn, const vector<Value> &args, int l, int c, bool named = false) { // named: the built-in takes `%name = value` itself
	for (const auto &a : args)
		if (isKwPack(a)) {
			bool pct = static_cast<PairedObject *>(a.ref.get())->pct;
			if (pct && named) continue;
			const std::string nm = static_cast<PairedObject *>(a.ref.get())->pairs.empty() ? "name" : static_cast<PairedObject *>(a.ref.get())->pairs[0].first.asString();
			throw UnknownArgumentError(std::string(fn) + (pct ? "() could not bind the named argument '" + nm + "' here (named arguments of a built-in are bound where the callee is known: write the name of the function, not a variable that holds it)" : "() got `" + nm + " = ...`, a pair, not a named argument"), l, c)
				.help("a named argument is written `%" + nm + " = value`");
		}
}

// The compiler calls the `__name` helpers with arguments of a fixed shape, but source code can name them and a damaged .ymc can pass anything:
// they check the shape instead of crashing.
static void internalShape(bool ok, const char *fn, int l, int c) {
	if (!ok)
		throw TypeError(std::string(fn) + " is internal to the compiler and got arguments of the wrong shape", l, c);
}

// keyword check plus arity: Missing/TooManyArgumentsError (hi < 0 means no upper limit)
static void checkArgs(const char *fn, const vector<Value> &args, size_t lo, long hi, int l, int c) {
	rejectKeywordArgs(fn, args, l, c);
	if (args.size() < lo)
		throw MissingArgumentError(std::string(fn) + "() needs " + (lo == 1 ? "an argument" : std::to_string(lo) + " arguments"), l, c);
	if (hi >= 0 && args.size() > (size_t)hi)
		throw TooManyArgumentsError(std::string(fn) + "() takes at most " + std::to_string(hi) + (hi == 1 ? " argument" : " arguments"), l, c);
}

void namedArgFail(const std::string &fn, const std::vector<Value> &args, const std::string &usage, int line, int col) {
	const size_t dot = fn.find('.');
	const std::string scope = dot == std::string::npos ? "" : "@" + fn.substr(0, dot), name = dot == std::string::npos ? fn : fn.substr(dot + 1);
	auto &rows = strictRows(scope, name);
	std::vector<std::string> given;
	bool pct = false;
	for (const Value &a : args) {
		const bool named = isKwPack(a) && static_cast<PairedObject *>(a.ref.get())->pct;
		pct |= named;
		given.push_back(named ? static_cast<PairedObject *>(a.ref.get())->pairs[0].first.asString() : "");
	}
	if (pct && !rows.empty()) {
		const NamedPlan pl = strictPlanNames(rows, given, dot == std::string::npos ? "'" + fn + "'" : fn);
		if (!pl.ok && pl.kind == "unknown") throw UnknownArgumentError(pl.error, line, col);
		if (!pl.ok && (pl.kind == "twice" || pl.kind == "arity")) throw TooManyArgumentsError(pl.error, line, col);
		if (!pl.ok) throw MissingArgumentError(pl.error, line, col);
	}
	throw UnknownArgumentError(fn + "() does not take keyword arguments", line, col).help("usage: " + fn + "(" + usage + ")");
}

void Interpreter::registerBuiltins() {

	// ========= CASTING ==========
	env->set("exit", Value::Native([](const vector<Value> &args, int l, int c) {
		checkArgs("exit", args, 0, 1, l, c);
		if (!args.empty() && args[0].type != ValueType::INT)
			throw TypeError("exit() needs an int status, got " + string(typeName(args[0].type)) + "()", l, c);
		if (!args.empty() && (args[0].iVal < 0 || args[0].iVal > 255))
			throw ValueError("exit() status must be between 0 and 255, got " + std::to_string(args[0].iVal), l, c);
		runExitDestructors(); // live objects are destroyed on exit too
		exit(args.empty() ? 0 : (int)args[0].iVal);
		return Value::None();
	}),
		false);
	NativeFunc intFn = [this](const vector<Value> &args, int l, int c) {
		checkArgs("int", args, 0, 1, l, c);
		if (args.empty())
			return Value::Int(0);
		auto mRes = [this](MethodCallExpr *m) {
			return this->Resolve_methods(m);
		};
		auto iRes = [this](std::string lib, std::vector<std::string> sym, std::shared_ptr<Env> targetEnv) {
			this->resolveImport(lib, sym, targetEnv);
		};
		auto dunder = tryCastDunder(args[0], "__to_int__", l, c, this->env, mRes, iRes);
		if (dunder.first) {
			if (dunder.second.type != ValueType::INT && dunder.second.type != ValueType::BIGINT)
				throw TypeError("__to_int__ must return an int, not " + string(typeName(dunder.second.type)), l, c);
			return dunder.second;
		}
		Value v = dunder.second;
		if (v.type == ValueType::FIXED)
			v = fixedToPlain(v); // int(uint8(5)) is the plain int 5; int(float32(2.5)) truncates like a float
		if (v.type == ValueType::INT)
			return v;
		if (v.type == ValueType::BIGINT) { // int(x) of a bigint: an int when it fits 64 bits, else OverflowError (2026-12-19)
			long long small;
			auto *bo = static_cast<BigIntObject *>(v.ref.get());
			if (bo->fitsInt64(small))
				return Value::Int(small);
			throw OverflowError(fwBigToIntMsg(*bo), l, c);
		}
		if (v.type == ValueType::BOOL)
			return Value::Int(v.asBool() ? 1 : 0);
		if (v.type == ValueType::FLOAT) {
			double d = v.asFloat();
			if (std::isnan(d))
				throw ValueError("Cannot convert nan to int", l, c);
			if (std::isinf(d))
				throw OverflowError("Cannot convert " + std::string(d < 0 ? "-inf" : "inf") + " to int", l, c);
			if (d >= (double)LLONG_MIN && d < 9223372036854775808.0) // (double)LLONG_MAX is 2**63 itself
				return Value::Int((long long)d);
			return bigFromDouble(d);
		}
		if (v.type == ValueType::STRING) {
			Value parsed;
			if (!parseWholeInt(v.asString(), parsed))
				throw ValueError("Invalid literal for int(): '" + v.asString() + "'", l, c);
			return parsed;
		}
		throw TypeError("Cannot cast '" + valueToString(v) + "' to int", l,
			c);
	};
	env->set("int", Value::Native(intFn), false);
	env->set("bigint", Value::Native([intFn](const vector<Value> &args, int l, int c) {
		rejectKeywordArgs("bigint", args, l, c);
		Value v;
		if (args.size() == 1) { // a bigint (or a uint64 above 2**63 - 1, which is one as a plain number) stays as it is: int() would raise
			Value a0 = args[0].type == ValueType::FIXED ? fixedToPlain(args[0]) : args[0];
			if (a0.type == ValueType::BIGINT)
				return a0;
		}
		try {
			v = intFn(args, l, c); // same conversions as int(), then widened
		} catch (LangError &e) {
			size_t at = e.message.find("int()");
			if (at != std::string::npos)
				e.message.replace(at, 5, "bigint()"); // the message names the function the user called
			else if (e.message.size() > 6 && e.message.compare(e.message.size() - 6, 6, "to int") == 0)
				e.message.replace(e.message.size() - 3, 3, "bigint");
			throw;
		}
		if (v.type == ValueType::INT)
			return Value::BigInt(std::make_shared<BigIntObject>(BigIntObject(v.asInt())));
		return v;
	}),
		false);
	// fixed-width constructors: uint8(300) raises OverflowError, uint8("12") parses, float32(1.1) rounds; byte is uint8
	for (const char *nm : {"int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64", "byte", "float32", "float64"}) {
		uint8_t k = fwFromName(nm);
		env->set(nm, Value::Native([k, nm](const vector<Value> &args, int l, int c) {
			checkArgs(nm, args, 0, 1, l, c);
			if (args.empty())
				return fwIsFloat(k) ? Value::FixedFloat(k, 0.0) : Value::Fixed(k, 0);
			Value v = args[0];
			while (v.type == ValueType::REFERENCE && v.get_ptr_safe())
				v = *v.get_ptr_safe();
			if (v.type == ValueType::STRING) {
				if (fwIsFloat(k)) {
					double d;
					if (!parseWholeFloat(v.asString(), d))
						throw ValueError("Could not convert string to " + std::string(fwName(k)) + ": '" + v.asString() + "'", l, c);
					v = Value::Float(d);
				} else if (!parseWholeInt(v.asString(), v))
					throw ValueError(std::string("Invalid literal for ") + nm + "(): '" + v.asString() + "'", l, c);
			}
			return fixedConvert(k, v); // errors carry no position yet: the VM fills in the call site
		}),
			false);
	}
	// c_char('a') / c_char(97): a C `char` (the type alias c_char is int8): a one-byte string gives its byte, a number must fit
	env->set("c_char", Value::Native([](const vector<Value> &args, int l, int c) {
		checkArgs("c_char", args, 0, 1, l, c);
		const uint8_t k = fwFromName("int8");
		if (args.empty())
			return Value::Fixed(k, 0);
		Value v = args[0];
		while (v.type == ValueType::REFERENCE && v.get_ptr_safe())
			v = *v.get_ptr_safe();
		if (v.type == ValueType::STRING) {
			const std::string &s = v.asString();
			if (s.size() != 1)
				throw ValueError("c_char() needs a string of exactly one byte (a one-character ASCII string), not " + std::to_string(s.size()) + " bytes", l, c);
			return Value::Fixed(k, (long long)(int8_t)(unsigned char)s[0]);
		}
		return fixedConvert(k, v);
	}),
		false);
	env->set("float", Value::Native([this](const vector<Value> &args, int l, int c) {
		checkArgs("float", args, 0, 1, l, c);
		if (args.empty())
			return Value::Float(0.0, false);
		auto mRes = [this](MethodCallExpr *m) {
			return this->Resolve_methods(m);
		};
		auto iRes = [this](std::string lib, std::vector<std::string> sym, std::shared_ptr<Env> targetEnv) {
			this->resolveImport(lib, sym, targetEnv);
		};
		auto dunder = tryCastDunder(args[0], "__to_float__", l, c, this->env, mRes, iRes);
		if (dunder.first) {
			if (!dunder.second.isNumber())
				throw TypeError("__to_float__ must return a number, not " + string(typeName(dunder.second.type)), l, c);
			if (dunder.second.type == ValueType::INT || dunder.second.type == ValueType::BIGINT)
				return Value::Float(dunder.second.asFloat());
			return dunder.second;
		}
		Value v = dunder.second;
		if (v.type == ValueType::FIXED)
			v = fixedToPlain(v);
		if (v.type == ValueType::FLOAT)
			return Value::Float(v.asFloat());
		if (v.type == ValueType::INT)
			return Value::Float((double)v.asInt());
		if (v.type == ValueType::BOOL)
			return Value::Float(v.asBool() ? 1.0 : 0.0);
		if (v.type == ValueType::BIGINT) {
			double d = v.asFloat();
			if (std::isinf(d))
				throw OverflowError("int too large to convert to float", l, c);
			return Value::Float(d);
		}
		if (v.type == ValueType::STRING) {
			double d;
			if (!parseWholeFloat(v.asString(), d))
				throw ValueError("Could not convert string to float: '" + v.asString() + "'", l, c);
			return Value::Float(d);
		}
		throw TypeError(
			"Cannot cast '" + valueToString(v) + "' to float", l, c);
	}),
		false);
	env->set("bool", Value::Native([this](const vector<Value> &args, int l, int c) {
		checkArgs("bool", args, 0, 1, l, c);
		if (args.empty())
			return Value::Bool(false);
		auto mRes = [this](MethodCallExpr *m) {
			return this->Resolve_methods(m);
		};
		auto iRes = [this](std::string lib, std::vector<std::string> sym, std::shared_ptr<Env> targetEnv) {
			this->resolveImport(lib, sym, targetEnv);
		};
		auto dunder = tryCastDunder(args[0], "__to_bool__", l, c, this->env, mRes, iRes);
		if (dunder.first)
			return Value::Bool(dunder.second.isTruthy()); // same truth `if obj` uses
		Value v = dunder.second;
		if (v.type == ValueType::STRING && v.asString() == "false")
			return Value::Bool(false);
		return Value::Bool(v.isTruthy());
	}),
		false);
	env->set("string", Value::Native([this](const vector<Value> &args, int l, int c) {
		checkArgs("string", args, 0, 1, l, c);
		if (args.empty())
			return Value::String("");
		auto mRes = [this](MethodCallExpr *m) {
			return this->Resolve_methods(m);
		};
		auto iRes = [this](std::string lib, std::vector<std::string> sym, std::shared_ptr<Env> targetEnv) {
			this->resolveImport(lib, sym, targetEnv);
		};
		auto dunder = tryCastDunder(args[0], "__display__", l, c, this->env, mRes, iRes); // same order as print and f-strings
		if (!dunder.first)
			dunder = tryCastDunder(args[0], "__to_string__", l, c, this->env, mRes, iRes);
		if (dunder.first) {
			if (dunder.second.type != ValueType::STRING)
				throw TypeError("__to_string__() must return a string, got " + string(typeName(dunder.second.type)), l, c);
			return dunder.second; // The dunder handled it!
		}
		Value v = dunder.second;
		switch (v.type) {
		case ValueType::INT:
			return Value::String(v.isAddress ? ptr_to_string(v.adress) : std::to_string(v.asInt()));
		case ValueType::BOOL:
			return Value::String(v.asBool() ? "true" : "false");
		case ValueType::STRING:
			return Value::String(v.asString());
		case ValueType::NONE:
			return Value::String("None", true);
		case ValueType::RANGE:
			return Value::String(valueToString(v));
		case ValueType::SET:
			return Value::String(valueToString(v));
		case ValueType::TUPLE:
			return Value::String(valueToString(v));
		case ValueType::LIST:
			return Value::String(valueToString(v));
		case ValueType::BIGINT:
		case ValueType::INSTANCE:
			return Value::String(valueToString(v)); // __display__, else <Class instance>
		default:
			return Value::String(valueToString(v));
		}
	}),
		false);
	// ======== CONSTRUCTOR ========
	env->set("range", Value::Native([this](const vector<Value> &args, int l, int c) {
		checkArgs("range", args, 1, 3, l, c);
		std::vector<Value> safeArgs = args;
		if (args.size() == 1) {
			auto mRes = [this](MethodCallExpr *m) {
				return this->Resolve_methods(m);
			};
			auto iRes = [this](std::string lib, std::vector<std::string> sym, std::shared_ptr<Env> targetEnv) {
				this->resolveImport(lib, sym, targetEnv);
			};
			auto dunder = tryCastDunder(args[0], "__to_range__", l, c, this->env, mRes, iRes);
			if (dunder.first)
				return dunder.second;
			safeArgs[0] = dunder.second;
			if (safeArgs[0].type == ValueType::RANGE)
				return safeArgs[0];
		}
		{ // fixed-width bounds must be one kind; a plain int next to them must fit it. The range itself counts in plain ints.
			uint8_t fk = FW_NONE;
			for (const auto &a : safeArgs)
				if (a.type == ValueType::FIXED) {
					if (fwIsFloat(fwKind(a)))
						throw TypeError("range() needs integer bounds, got " + std::string(fwName(fwKind(a))), l, c);
					if (fk != FW_NONE && fk != fwKind(a))
						throw TypeError(std::string("range() arguments have different fixed-width types (") + fwName(fk) + " and " + fwName(fwKind(a)) + "): cast them to one type", l, c);
					fk = fwKind(a);
				}
			if (fk != FW_NONE)
				for (auto &a : safeArgs) {
					if (a.type == ValueType::INT && !fwFits(fk, a.iVal))
						throw OverflowError(fwCtorOverflowMsg(fk, std::to_string(a.iVal)), l, c);
					if (a.type == ValueType::FIXED)
						a = fixedToPlain(a);
				}
		}
		for (const auto &a : safeArgs)
			if (a.type != ValueType::INT && a.type != ValueType::FLOAT && a.type != ValueType::BOOL && a.type != ValueType::BIGINT)
				throw TypeError("range() arguments must be numbers, got " + std::string(typeName(a.type)) + "()", l, c);
		checkRangeBounds(safeArgs[0], safeArgs.size() > 1 ? safeArgs[1] : safeArgs[0], safeArgs.size() > 2 ? safeArgs[2] : safeArgs[0], l, c);
		double start = 0, end = 0, step = 1;
		bool isFloat = false;
		auto checkFloat = [&](const Value &v) {
			if (v.type == ValueType::FLOAT)
				isFloat = true;
		};
		if (safeArgs.size() == 1) {
			checkFloat(safeArgs[0]);
			end = safeArgs[0].asFloat();
		} else if (safeArgs.size() >= 2) {
			checkFloat(safeArgs[0]);
			checkFloat(safeArgs[1]);
			start = safeArgs[0].asFloat();
			end = safeArgs[1].asFloat();
		}
		if (safeArgs.size() == 3) {
			checkFloat(safeArgs[2]);
			step = safeArgs[2].asFloat();
		}
		if (step == 0)
			throw ValueError("range() step must not be zero", l, c);
		return Value::Range(start, end, step, true, false, isFloat);
	}),
		false);
	env->set("list", Value::Native([this](const vector<Value> &args, int l, int c) {
		rejectKeywordArgs("list", args, l, c);
		if (args.empty())
			return Value::List({});
		if (args.size() == 1) {
			auto mRes = [this](MethodCallExpr *m) {
				return this->Resolve_methods(m);
			};
			auto iRes = [this](std::string lib, std::vector<std::string> sym, std::shared_ptr<Env> targetEnv) {
				this->resolveImport(lib, sym, targetEnv);
			};
			auto dunder = tryCastDunder(args[0], "__to_list__", l, c, this->env, mRes, iRes);
			if (dunder.first) {
				if (dunder.second.type != ValueType::LIST)
					throw TypeError("__to_list__ must return a list, not " + string(typeName(dunder.second.type)), l, c);
				return dunder.second;
			}
			Value src = dunder.second;
			if (src.type == ValueType::INSTANCE) {
				auto walked = traverseToList(src, this->env, mRes, iRes, l, c);
				if (walked.first)
					return walked.second;
			}
			if (src.type == ValueType::RANGE) {
				auto *r = static_cast<RangeObject *>(src.ref.get());
				vector<Value> elems;
				long long rk = 0; // ruling 10: element k is start + step * k, never a running sum
				double current = rangeNth(r, 0);
				if ((r->step > 0 && r->start > r->end) || (r->step < 0 && r->start < r->end) || r->step == 0)
					return Value::List({});
				double diff = std::abs(r->end - r->start);
				double steps = diff / std::abs(r->step);
				if (steps > 1000000)
					throw MemoryError("MemoryError: Range too large to convert to list", l, c);
				while (true) {
					bool cond = (r->step > 0) ? (r->endInclusive ? (current <= r->end) : (current < r->end))
													  : (r->endInclusive ? (current >= r->end) : (current > r->end));
					if (!cond)
						break;
					elems.push_back(r->isFloat ? Value::Float(current) : Value::Int((long long)current));
					current = rangeNth(r, ++rk);
				}
				return Value::List(elems);
			}
			if (src.type == ValueType::BYTES) {
				std::vector<Value> res;
				res.reserve(bytesOf(src).size());
				for (uint8_t b : bytesOf(src))
					res.push_back(Value::Fixed(FW_U8, b));
				return Value::List(res);
			}
			if (src.type == ValueType::SET) {
				auto *s = static_cast<SetObject *>(src.ref.get());
				std::vector<Value> res(s->elements.begin(), s->elements.end());
				return Value::List(res);
			}
			if (src.type == ValueType::TUPLE)
				return Value::List(static_cast<TupleObject *>(src.ref.get())->elements);
			if (src.type == ValueType::VECTOR)
				return Value::List(static_cast<VectorObject *>(src.ref.get())->elements);
			if (src.type == ValueType::LIST) {
				if (src.isConst) { // inner containers of a const list must not become writable through the copy
					Value cp = deepCopy(src);
					cp.isConst = false;
					return cp;
				}
				return Value::List(static_cast<ListObject *>(src.ref.get())->elements);
			}
			if (src.type == ValueType::STRING) {
				std::vector<Value> chars;
				for (char ch : src.asString())
					chars.push_back(Value::String(string(1, ch)));
				return Value::List(chars);
			}
			if (src.type == ValueType::DICT) {
				std::vector<Value> keys;
				for (auto &kv : static_cast<DictObject *>(src.ref.get())->items)
					keys.push_back(dictKeyOut(kv.first));
				return Value::List(keys);
			}
			return Value::List({src});
		}
		vector<Value> vals;
		vals.reserve(args.size());
		for (auto &v : args)
			vals.push_back(v);
		return Value::List(vals);
	}),
		false);
	env->set("bytes", Value::Native([](const vector<Value> &args, int l, int c) {
		rejectKeywordArgs("bytes", args, l, c);
		return bytesConstruct(args, l, c);
	}),
		false);
	env->set("set", Value::Native([this](const vector<Value> &args, int l, int c) {
		rejectKeywordArgs("set", args, l, c);
		ValueSet elems;
		if (args.empty())
			return Value::Set({});
		if (args.size() == 1) {
			auto mRes = [this](MethodCallExpr *m) {
				return this->Resolve_methods(m);
			};
			auto iRes = [this](std::string lib, std::vector<std::string> sym, std::shared_ptr<Env> targetEnv) {
				this->resolveImport(lib, sym, targetEnv);
			};
			auto dunder = tryCastDunder(args[0], "__to_set__", l, c, this->env, mRes, iRes);
			if (dunder.first) {
				if (dunder.second.type != ValueType::SET)
					throw TypeError("__to_set__ must return a set, not " + string(typeName(dunder.second.type)), l, c);
				return dunder.second;
			}
			Value src = dunder.second;
			if (src.type == ValueType::INSTANCE) {
				auto walked = traverseToList(src, this->env, mRes, iRes, l, c);
				if (walked.first) {
					for (auto &e : static_cast<ListObject *>(walked.second.ref.get())->elements)
						setAdd(elems, e);
					return Value::Set(elems);
				}
			}
			if (src.type == ValueType::LIST) {
				auto *listObj = static_cast<ListObject *>(src.ref.get());
				for (auto &e : listObj->elements)
					setAdd(elems, e);
			} else if (src.type == ValueType::BYTES) {
				for (uint8_t b : bytesOf(src))
					setAdd(elems, Value::Fixed(FW_U8, b));
			} else if (src.type == ValueType::RANGE) {
				auto *r = static_cast<RangeObject *>(src.ref.get());
				long long rk = 0; // ruling 10: element k is start + step * k, never a running sum
				double current = rangeNth(r, 0);
				while (true) {
					bool cond = (r->step > 0) ? (r->endInclusive ? (current <= r->end) : (current < r->end))
													  : (r->endInclusive ? (current >= r->end) : (current > r->end));
					if (!cond)
						break;
					setAdd(elems, r->isFloat ? Value::Float(current) : Value::Int((long long)current));
					current = rangeNth(r, ++rk);
				}
			} else if (src.type == ValueType::VECTOR) {
				for (const auto &d : static_cast<VectorObject *>(src.ref.get())->elements)
					setAdd(elems, d);
			} else if (src.type == ValueType::STRING) {
				for (char ch : src.asString())
					setAdd(elems, Value::String(string(1, ch)));
			} else if (src.type == ValueType::SET) {
				for (auto &e : static_cast<SetObject *>(src.ref.get())->elements)
					setAdd(elems, e);
			} else if (src.type == ValueType::TUPLE) {
				for (auto &e : static_cast<TupleObject *>(src.ref.get())->elements)
					setAdd(elems, e);
			} else if (src.type == ValueType::DICT) {
				for (auto &kv : static_cast<DictObject *>(src.ref.get())->items)
					setAdd(elems, kv.first);
			} else {
				setAdd(elems, src);
			}
			return Value::Set(elems);
		}
		for (auto &arg : args)
			setAdd(elems, arg);
		return Value::Set(elems);
	}),
		false);
	env->set("tuple", Value::Native([this](const vector<Value> &args, int l, int c) {
		rejectKeywordArgs("tuple", args, l, c);
		if (args.empty())
			return Value::Tuple({});
		if (args.size() == 1) {
			auto mRes = [this](MethodCallExpr *m) {
				return this->Resolve_methods(m);
			};
			auto iRes = [this](std::string lib, std::vector<std::string> sym, std::shared_ptr<Env> targetEnv) {
				this->resolveImport(lib, sym, targetEnv);
			};
			auto dunder = tryCastDunder(args[0], "__to_tuple__", l, c, this->env, mRes, iRes);
			if (dunder.first) {
				if (dunder.second.type != ValueType::TUPLE)
					throw TypeError("__to_tuple__ must return a tuple, not " + string(typeName(dunder.second.type)), l, c);
				return dunder.second;
			}
			Value src = dunder.second;
			if (src.type == ValueType::INSTANCE) {
				auto walked = traverseToList(src, this->env, mRes, iRes, l, c);
				if (walked.first)
					return Value::Tuple(static_cast<ListObject *>(walked.second.ref.get())->elements);
			}
			if (src.type == ValueType::LIST)
				return Value::Tuple(static_cast<ListObject *>(src.ref.get())->elements);
			if (src.type == ValueType::BYTES) {
				std::vector<Value> res;
				for (uint8_t b : bytesOf(src))
					res.push_back(Value::Fixed(FW_U8, b));
				return Value::Tuple(res);
			}
			if (src.type == ValueType::SET) {
				auto s = static_cast<SetObject *>(src.ref.get())->elements;
				std::vector<Value> v(s.begin(), s.end());
				return Value::Tuple(v);
			}
			if (src.type == ValueType::RANGE) {
				auto *r = static_cast<RangeObject *>(src.ref.get());
				vector<Value> elems;
				long long rk = 0; // ruling 10: element k is start + step * k, never a running sum
				double current = rangeNth(r, 0);
				while (true) {
					bool cond = (r->step > 0) ? (r->endInclusive ? current <= r->end : current < r->end)
													  : (r->endInclusive ? current >= r->end : current > r->end);
					if (!cond)
						break;
					elems.push_back(r->isFloat ? Value::Float(current) : Value::Int((long long)current));
					current = rangeNth(r, ++rk);
				}
				return Value::Tuple(elems);
			}
			if (src.type == ValueType::TUPLE)
				return src;
			if (src.type == ValueType::VECTOR)
				return Value::Tuple(static_cast<VectorObject *>(src.ref.get())->elements);
			if (src.type == ValueType::STRING) {
				std::vector<Value> chars;
				for (char ch : src.asString())
					chars.push_back(Value::String(string(1, ch)));
				return Value::Tuple(chars);
			}
			if (src.type == ValueType::DICT) {
				std::vector<Value> keys;
				for (auto &kv : static_cast<DictObject *>(src.ref.get())->items)
					keys.push_back(kv.first);
				return Value::Tuple(keys);
			}
			return Value::Tuple({src});
		}
		vector<Value> elems;
		elems.reserve(args.size());
		for (auto &arg : args)
			elems.push_back(arg);
		return Value::Tuple(elems);
	}),
		false);
	env->set("dict", Value::Native([this](const vector<Value> &args, int l, int c) {
		if (args.empty())
			return Value::Dict({});
		if (args.size() == 1) {
			auto mRes = [this](MethodCallExpr *m) {
				return this->Resolve_methods(m);
			};
			auto iRes = [this](std::string lib, std::vector<std::string> sym, std::shared_ptr<Env> targetEnv) {
				this->resolveImport(lib, sym, targetEnv);
			};
			auto dunder = tryCastDunder(args[0], "__to_dict__", l, c, this->env, mRes, iRes);
			if (dunder.first) {
				if (dunder.second.type != ValueType::DICT)
					throw TypeError("__to_dict__ must return a dict, not " + string(typeName(dunder.second.type)), l, c);
				return dunder.second;
			}
		}
		ValueMap map;
		for (size_t i = 0; i < args.size(); i++) {
			Value v = args[i];
			while (v.type == ValueType::REFERENCE) {
				if (!v.get_ptr_safe())
					throw RuntimeError("Null reference in dict()", l, c);
				v = *(v.get_ptr_safe());
			}
			if (v.type != ValueType::PAIRED) {
				throw TypeError("dict() requires 'key : value' arguments or 'pair()' objects", l, c);
			}
			auto *pObj = static_cast<PairedObject *>(v.ref.get());
			for (const auto &pair : pObj->pairs) {
				Value key = pair.first;
				Value val = pair.second;
				if (key.type == ValueType::LIST || key.type == ValueType::BYTES || key.type == ValueType::SET || key.type == ValueType::DICT) {
					if (key.type == ValueType::DICT)
						throw TypeError("Dictionary cannot be used as a key (unhashable)", l, c);
					key = deepCopy(key);
					key.isConst = true;
				}
				map[key] = val;
			}
		}
		return Value::Dict(map);
	}),
		false);
	// ======= INTROSPECTION =======
	env->set("__closure", Value::Native([](const vector<Value> &args, int l, int c) { // `function<<a, @b>>(...)`: the compiler passes the function and the captured values
		internalShape(!args.empty() && args[0].type == ValueType::FUNCTION && args[0].ref && args.size() - 1 == (size_t) static_cast<FunctionObject *>(args[0].ref.get())->captureSlots, "__closure", l, c);
		auto *t = static_cast<FunctionObject *>(args[0].ref.get());
		auto *fo = new FunctionObject(t->params, t->returnType, t->defaultRetArgs, t->returnsConst, t->body, nullptr, t->isCached, t->chunk, t->returnsRef);
		fo->returnSpec = t->returnSpec;
		fo->defaultRetChunks = t->defaultRetChunks;
		fo->name = t->name;
		fo->owner = t->owner;
		fo->module = t->module;
		fo->origin = args[0].ref;
		fo->captureSlots = t->captureSlots;
		fo->captured.assign(args.begin() + 1, args.end());
		for (auto &cv : fo->captured) // an `@` capture of a local keeps the variable alive: when its frame ends the closure takes it over
			if (cv.type == ValueType::REFERENCE)
				if (auto *sr = dynamic_cast<StackRefObject *>(cv.ref.get()))
					if (auto life = sr->life.lock()) {
						if (life->closers.size() <= sr->index)
							life->closers.resize(sr->index + 1);
						life->closers[sr->index].push_back(std::static_pointer_cast<StackRefObject>(cv.ref));
					}
		Value v;
		v.type = ValueType::FUNCTION;
		v.ref = std::shared_ptr<HeapObject>(fo);
		return v;
	}),
		false);
	env->set("__istype", Value::Native([](const vector<Value> &args, int l, int c) { // `x is int`: the compiler rewrites it to this
		internalShape(args.size() == 2, "__istype", l, c);
		return Value::Bool(ylang_tt::valueIsType(args[0], args[1].asString()));
	}),
		false);
	env->set("__nativetypeof", Value::Native([](const vector<Value> &args, int l, int c) { internalShape(!args.empty(), "__nativetypeof", l, c); return args[0]; }), false); // typeof of a strict native container (D191): (name, value)
	env->set("__sa_from", Value::Native([](const vector<Value> &args, int l, int c) { // `stack_array[T, N](xs)` (D191): (list, N, "stack_array[T, N]") -> a copy of the list, its length checked
		internalShape(args.size() == 3 && args[0].type == ValueType::LIST && args[0].ref && args[1].type == ValueType::INT, "__sa_from", l, c);
		auto &el = static_cast<ListObject *>(args[0].ref.get())->elements;
		if ((long long)el.size() != args[1].asInt())
			throw ValueError(args[2].asString() + ": the list has " + std::to_string(el.size()) + " element" + (el.size() == 1 ? "" : "s") + ", not " + std::to_string(args[1].asInt()), l, c);
		return Value::List(std::vector<Value>(el.begin(), el.end()));
	}),
		false);
	env->set("__sa_rep", Value::Native([](const vector<Value> &args, int l, int c) { // `[row] * N` of a matrix (D191): N separate copies of the row
		internalShape(args.size() == 2 && args[1].type == ValueType::INT, "__sa_rep", l, c);
		std::vector<Value> rows;
		rows.reserve(args[1].asInt());
		for (long long i = 0; i < args[1].asInt(); i++)
			rows.push_back(deepCopy(args[0]));
		return Value::List(rows);
	}),
		false);
	env->set("typeof", Value::Native([](const vector<Value> &args, int l, int c) {
		checkArgs("typeof", args, 1, 1, l, c);
		switch (args[0].type) {
		case ValueType::NOTYPE:
			return Value::String("NoType");
		case ValueType::INT:
			return Value::String("integer");
		case ValueType::FIXED:
			return Value::String(fwName(fwKind(args[0]))); // "uint8", "float32": the exact type
		case ValueType::FLOAT:
			return Value::String("float");
		case ValueType::BOOL:
			return Value::String("boolean");
		case ValueType::STRING:
			return Value::String("string");
		case ValueType::LIST:
			return Value::String("list");
		case ValueType::BYTES:
			return Value::String("bytes");
		case ValueType::RANGE:
			return Value::String("range");
		case ValueType::SET:
			return Value::String("set");
		case ValueType::TUPLE:
			return Value::String("tuple");
		case ValueType::DICT:
			return Value::String("dictionary");
		case ValueType::FUNCTION:
			return Value::String("function");
		case ValueType::VECTOR:
			return Value::String("vector");
		case ValueType::NATIVE_FUNCTION:
			if (!static_cast<NativeFunctionObject *>(args[0].ref.get())->held.empty())
				return Value::String("bound method"); // `let g = obj.method`
			if (!static_cast<NativeFunctionObject *>(args[0].ref.get())->name.empty())
				return Value::String("function"); // a user function of a transpiled program
			return Value::String("native function");
		case ValueType::SLICE:
			return Value::String("slice");
		case ValueType::OVERLOAD:
			return Value::String("function");
		case ValueType::FILE:
			return Value::String("file");
		case ValueType::PAIRED:
			return Value::String("pair");
		case ValueType::BIGINT:
			return Value::String("integer");
		case ValueType::CLASS:
			return Value::String("class");
		case ValueType::INSTANCE:
			return Value::String("instance");
		case ValueType::SUPER:
			return Value::String("function");
		case ValueType::ERROR:
			return Value::String("error");
		case ValueType::NONE:
			return Value::String("None");
		case ValueType::REFERENCE:
			return Value::String(args[0].get_ptr_safe() == deadRefTarget() ? "NoType" : "Reference"); // a dead reference reads NoType
		default:
			return Value::String("Unknown type: " + to_string(static_cast<int>(args[0].type)));
		}
	}),
		false);
	env->set("isLocked", Value::Native([](const vector<Value> &args, int l, int c) {
		checkArgs("isLocked", args, 1, 1, l, c);
		return Value::Bool(args[0].isLocked);
	}),
		false);
	env->set("isConst", Value::Native([](const vector<Value> &args, int l, int c) {
		checkArgs("isConst", args, 1, 1, l, c);
		return Value::Bool(args[0].isConst);
	}),
		false);
	env->set("length", Value::Native([this](const vector<Value> &args, int l, int c) {
		checkArgs("length", args, 1, 1, l, c);
		auto mRes = [this](MethodCallExpr *m) { return this->Resolve_methods(m); };
		auto iRes = [this](std::string lib, std::vector<std::string> sym, std::shared_ptr<Env> targetEnv) {
			this->resolveImport(lib, sym, targetEnv);
		};
		auto dunder = tryCastDunder(args[0], "__count__", l, c, this->env, mRes, iRes);
		if (dunder.first) {
			if (dunder.second.type != ValueType::INT && dunder.second.type != ValueType::BIGINT)
				throw TypeError("__count__ must return an int, not " + string(typeName(dunder.second.type)), l, c);
			if (dunder.second.type == ValueType::BIGINT || dunder.second.asInt() < 0)
				throw ValueError("__count__ must return a non-negative int that fits in 64 bits", l, c);
			return dunder.second;
		}
		Value v = dunder.second;
		if (v.type == ValueType::LIST) {
			auto *list = static_cast<ListObject *>(v.ref.get());
			return Value::Int(list->elements.size());
		} else if (v.type == ValueType::BYTES) {
			return Value::Int(bytesOf(v).size());
		} else if (v.type == ValueType::STRING) {
			return Value::Int(v.asString().size());
		} else if (v.type == ValueType::SET) {
			auto *s = static_cast<SetObject *>(v.ref.get());
			return Value::Int(s->elements.size());
		} else if (v.type == ValueType::VECTOR) {
			return Value::Int(static_cast<VectorObject *>(v.ref.get())->elements.size());
		} else if (v.type == ValueType::TUPLE) {
			auto *t = static_cast<TupleObject *>(v.ref.get());
			return Value::Int(t->elements.size());
		} else if (v.type == ValueType::DICT) {
			auto *d = static_cast<DictObject *>(v.ref.get());
			return Value::Int(d->items.size());
		} else if (v.type == ValueType::PAIRED) {
			return Value::Int(static_cast<PairedObject *>(v.ref.get())->pairs.size());
		} else if (v.type == ValueType::FILE) {
			return Value::Int(fileSizeOf(static_cast<FileObject *>(v.ref.get()), l, c)); // size in bytes
		} else if (v.type == ValueType::RANGE) {
				return Value::Int(rangeLength(static_cast<RangeObject *>(v.ref.get())));
		} else {
			throw TypeError("Object of type " + std::string(typeName(v.type)) + " has no length", l, c);
		}
	}),
		false);
	env->set("sum", Value::Native([](const vector<Value> &args, int l, int c) {
		checkArgs("sum", args, 1, -1, l, c);
		Value total = Value::Int(0);
		bool have = false; // N9: an empty list typed list[float] sums to a float (the checker says float)
		// elements are added with the language's own `+`: int overflow becomes BigInt, a float makes a float, vectors add up to a vector,
		// lists concatenate. Only the argument itself is unpacked (list, tuple, set, range, or a lone vector), never its elements.
		auto add = [&](Value v) {
			while (v.type == ValueType::REFERENCE && v.get_ptr_safe())
				v = *v.get_ptr_safe();
			bool num = v.type == ValueType::INT || v.type == ValueType::FLOAT || v.type == ValueType::BIGINT || v.type == ValueType::BOOL || v.type == ValueType::FIXED;
			if (!num && v.type != ValueType::VECTOR && v.type != ValueType::LIST && v.type != ValueType::TUPLE)
				throw TypeError("sum() encountered non-numeric type: " + (v.type == ValueType::NONE ? string("None") : string(typeName(v.type)) + "()"), l, c);
			if (!have) {
				{ Value zero = Value::Int(0); zero.fw = 0x40; total = num ? EvaluateConstBinary(TokenType::PLUS, zero, v) : deepCopy(v); }
				have = true;
				return;
			}
			try {
				total = EvaluateConstBinary(TokenType::PLUS, total, v);
			} catch (const std::runtime_error &e) {
				throw TypeError(string("sum() cannot add these values: ") + e.what(), l, c);
			}
		};
		for (const auto &arg : args) {
			Value v = arg;
			while (v.type == ValueType::REFERENCE && v.get_ptr_safe())
				v = *v.get_ptr_safe();
			switch (v.type) {
			case ValueType::BYTES: // plain ints: the sum of bytes does not stop at 255
				for (uint8_t b : bytesOf(v))
					add(Value::Int(b));
				break;
			case ValueType::LIST: {
				auto *lo = static_cast<ListObject *>(v.ref.get());
				if (!have && total.type == ValueType::INT) total = seqStart(v, 0);
				for (const auto &e : lo->elements)
					add(e);
				break;
			}
			case ValueType::TUPLE:
				for (const auto &e : static_cast<TupleObject *>(v.ref.get())->elements)
					add(e);
				break;
			case ValueType::SET:
				if (!have && total.type == ValueType::INT) total = seqStart(v, 0);
				for (const auto &e : static_cast<SetObject *>(v.ref.get())->elements)
					add(e);
				break;
			case ValueType::VECTOR:
				if (args.size() == 1) {
					for (const auto &e : static_cast<VectorObject *>(v.ref.get())->elements)
						add(e);
					break;
				}
				add(v);
				break;
			case ValueType::RANGE: {
				auto *r = static_cast<RangeObject *>(v.ref.get());
				long long rk = 0; // ruling 10: element k is start + step * k, never a running sum
				double current = rangeNth(r, 0);
				long long n = rangeLength(r);
				for (long long i = 0; i < n; i++, current = rangeNth(r, ++rk))
					add(r->isFloat ? Value::Float(current) : Value::Int((long long)current));
				break;
			}
			default:
				add(v);
			}
		}
		return total;
	}),
		false);
	env->set("__forref_check", Value::Native([](const vector<Value> &args, int l, int c) {
		internalShape(!args.empty(), "__forref_check", l, c);
		const Value *v = &args[0];
		while (v->type == ValueType::REFERENCE && v->get_ptr_safe())
			v = v->get_ptr_safe();
		if (v->type == ValueType::DICT)
			throw OwnershipError("Cannot loop over the keys of a dictionary by reference", l, c)
				.help("a single loop variable gets the keys, which cannot be changed in place; write `for k, @v in d` to change the values");
		return args[0];
	}),
		false);
	env->set("__kwp", Value::Native([](const vector<Value> &args, int l, int c) { // `%name = value` that is not resolved at compile time: a named-argument pack the callee binds by name
		internalShape(args.size() == 2 && args[0].type == ValueType::STRING, "__kwp", l, c);
		Value v = Value::Paired({{args[0], args[1]}});
		static_cast<PairedObject *>(v.ref.get())->pct = true;
		return v;
	}),
		false);
	env->set("__named_fail", Value::Native([](const vector<Value> &args, int l, int c) -> Value { // a call whose named arguments cannot be bound (found at compile time): the error is raised here, where the call runs
		internalShape(args.size() == 2 && args[0].type == ValueType::STRING && args[1].type == ValueType::STRING, "__named_fail", l, c);
		const std::string &k = args[0].asString(), &m = args[1].asString();
		if (k == "unknown") throw UnknownArgumentError(m, l, c);
		if (k == "twice" || k == "arity") throw TooManyArgumentsError(m, l, c);
		if (k == "order") throw ArgumentError(m, l, c);
		throw MissingArgumentError(m, l, c);
	}),
		false);
	env->set("pair", Value::Native([](const vector<Value> &args, int l, int c) {
		checkArgs("pair", args, 2, 2, l, c);
		auto extract = [&](Value v) -> vector<Value> {
			if (v.type == ValueType::LIST)
				return static_cast<ListObject *>(v.ref.get())->elements;
			if (v.type == ValueType::SET) {
				auto st = static_cast<SetObject *>(v.ref.get())->elements;
				std::vector<Value> s;
				s.reserve(st.size());
				s.assign(st.begin(), st.end());
				return s;
			}
			if (v.type == ValueType::TUPLE)
				return static_cast<TupleObject *>(v.ref.get())->elements;
			if (v.type == ValueType::RANGE) {
				auto *r = static_cast<RangeObject *>(v.ref.get());
				vector<Value> rvals;
				long long rk = 0; // ruling 10: element k is start + step * k, never a running sum
				double current = rangeNth(r, 0);
				while (true) {
					bool cond = (r->step > 0)
										? (r->endInclusive ? current <= r->end
																 : current < r->end)
										: (r->endInclusive ? current >= r->end
																 : current > r->end);
					if (!cond)
						break;
					rvals.push_back(r->isFloat ? Value::Float(current)
														: Value::Int((long long)current));
					current = rangeNth(r, ++rk);
				}
				return rvals;
			}
			throw TypeError(
				"pair() arguments must be containers (list, set, tuple, "
				"range)",
				l, c);
			return {};
		};
		vector<Value> rawKeys = extract(args[0]);
		vector<Value> vals = extract(args[1]);
		vector<Value> uniqueKeys;
		for (const auto &k : rawKeys) {
			bool seen = false;
			for (const auto &u : uniqueKeys)
				if (k.strictEquals(u)) {
					seen = true;
					break;
				}
			if (!seen)
				uniqueKeys.push_back(k);
		}
		size_t count = std::min(uniqueKeys.size(), vals.size());
		std::vector<std::pair<Value, Value>> finalPairs;
		finalPairs.reserve(count);
		for (size_t i = 0; i < count; i++) {
			finalPairs.push_back({uniqueKeys[i], vals[i]});
		}
		Value pv = Value::Paired(finalPairs);
		static_cast<PairedObject *>(pv.ref.get())->plain = true;
		return pv;
	}),
		false);
	env->set("__format__", Value::Native([](const vector<Value> &args, int l, int c) {
		if (args.size() != 2 || args[1].type != ValueType::STRING)
			throw ArgumentError("__format__(value, spec) is used by f-strings", l, c);
		return Value::String(applyFormatSpec(args[0], args[1].asString(), l, c));
	}),
		false);
	env->set("swap", Value::Native([](const vector<Value> &args, int l, int c) {
		checkArgs("swap", args, 2, 2, l, c);
		if (args[0].type != ValueType::REFERENCE ||
			 args[1].type != ValueType::REFERENCE) {
			throw TypeError("swap requires references. use swap(@a, @b)", l, c);
		}
		auto *val1 = args[0].get_ptr_safe();
		auto *val2 = args[1].get_ptr_safe();
		if (!val1 || !val2)
			throw RuntimeError("cannot swap null references", l, c);
		if (val1->isConst || val2->isConst || args[0].isConst || args[1].isConst) // (an element of a const list: only the reference is const)
			throw ConstError("cannot swap constants", l, c);
		Value first = *val1, second = *val2; // (the checks may widen an int: into copies, the second one can still raise)
		checkRefWrite(args[0], second, l, c); // a variable with a declared type, an element of a typed list or dict
		checkRefWrite(args[1], first, l, c);
		if ((val1->isLocked && lockForbids(args[0], *val1, second)) || (val2->isLocked && lockForbids(args[1], *val2, first)))
			throw ConstError("cannot change the type of the locked variables", l, c);
		std::swap(first.isLocked, second.isLocked); // a lock belongs to the variable, not to the value
		*val1 = std::move(second);
		*val2 = std::move(first);
		return Value::None();
	}),
		false);
	// max(a, b, ...) or max(collection); `wantMax` picks the direction
	auto extremum = [this](const char *fn, bool wantMax, const vector<Value> &args, int l, int c) {
		rejectKeywordArgs(fn, args, l, c);
		if (args.empty())
			throw MissingArgumentError(std::string(fn) + "() takes a collection or at least 2 arguments", l, c);
		vector<Value> items;
		if (args.size() == 1) {
			Value src = args[0];
			while (src.type == ValueType::REFERENCE && src.get_ptr_safe())
				src = *src.get_ptr_safe();
			if (src.type == ValueType::LIST)
				items = static_cast<ListObject *>(src.ref.get())->elements;
			else if (src.type == ValueType::TUPLE)
				items = static_cast<TupleObject *>(src.ref.get())->elements;
			else if (src.type == ValueType::BYTES)
				iterToVec(src, items);
			else if (src.type == ValueType::VECTOR)
				items = static_cast<VectorObject *>(src.ref.get())->elements;
			else if (src.type == ValueType::SET) {
				auto &e = static_cast<SetObject *>(src.ref.get())->elements;
				items.assign(e.begin(), e.end());
			} else if (src.type == ValueType::DICT) {
				for (auto &kv : static_cast<DictObject *>(src.ref.get())->items)
					items.push_back(dictKeyOut(kv.first));
			} else if (src.type == ValueType::RANGE) {
				auto *r = static_cast<RangeObject *>(src.ref.get());
				double cur = rangeNth(r, 0);
				long long n = rangeLength(r), rk = 0;
				for (long long i = 0; i < n; i++, cur = rangeNth(r, ++rk))
					items.push_back(r->isFloat ? Value::Float(cur) : Value::Int((long long)cur));
			} else
				throw ArgumentError(std::string(fn) + "() takes a collection or at least 2 arguments", l, c);
			if (items.empty())
				throw ValueError(std::string(fn) + "() of an empty collection", l, c);
		} else if (args.size() >= 2)
			items = args;
		else
			throw ArgumentError(std::string(fn) + "() takes a collection or at least 2 arguments", l, c);
		auto mRes = [this](MethodCallExpr *m) {
			return this->Resolve_methods(m);
		};
		auto iRes = [this](std::string lib, std::vector<std::string> sym, std::shared_ptr<Env> targetEnv) {
			this->resolveImport(lib, sym, targetEnv);
		};
		Value best = items[0];
		for (size_t i = 1; i < items.size(); i++) {
			bool better = wantMax ? lessValue(best, items[i], this->env, mRes, iRes)
										 : lessValue(items[i], best, this->env, mRes, iRes);
			if (better)
				best = items[i];
		}
		return best;
	};
	env->set("max", Value::Native([extremum](const vector<Value> &args, int l, int c) {
		return extremum("max", true, args, l, c);
	}),
		false);
	env->set("min", Value::Native([extremum](const vector<Value> &args, int l, int c) {
		return extremum("min", false, args, l, c);
	}),
		false);
	// ============ I/O ============
	// print leaves the cursor on the line; println ends it
	env->set("print", Value::Native([this](const vector<Value> &args, int l, int c) {
		rejectKeywordArgs("print", args, l, c, true);
		return this->nativePrint(args, l, c, false);
	}),
		false);
	env->set("println", Value::Native([this](const vector<Value> &args, int l, int c) {
		rejectKeywordArgs("println", args, l, c, true);
		return this->nativePrint(args, l, c, true);
	}),
		false);
	env->set("eprint", Value::Native([this](const vector<Value> &args, int l, int c) {
		rejectKeywordArgs("eprint", args, l, c, true);
		return this->nativePrint(args, l, c, false, true);
	}),
		false);
	env->set("eprintln", Value::Native([this](const vector<Value> &args, int l, int c) {
		rejectKeywordArgs("eprintln", args, l, c, true);
		return this->nativePrint(args, l, c, true, true);
	}),
		false);
	env->set("input", Value::Native([](const vector<Value> &args, int l, int c) {
		checkArgs("input", args, 0, 2, l, c);
		string prompt;
		if (!args.empty())
			prompt = valueToString(args[0]);
		std::cout << prompt;
		std::cout.flush();
		if (g_concActive && !concStdinBuffered())
			concWaitFd(0, false, l, c); // other tasks keep running while this one waits for a line (pipes and terminals)
		if (std::cin.fail())
			std::cin.clear();
		string line;
		if (!std::getline(std::cin, line))
			throw EOFError("input ended: no more lines to read", l, c);
		if (args.size() > 1) {
			ValueType targetType = args[1].type;
			if (targetType == ValueType::INT) {
				Value parsed;
				if (!parseWholeInt(line, parsed))
					throw ValueError("Could not convert input '" + line + "' to int", l, c);
				return parsed;
			} else if (targetType == ValueType::FLOAT) {
				double d;
				if (!parseWholeFloat(line, d))
					throw ValueError("Could not convert input '" + line + "' to float", l, c);
				return Value::Float(d);
			} else if (targetType == ValueType::BOOL)
			{
				if (line != "true" && line != "false")
					throw ValueError("Could not convert input '" + line + "' to bool (expected true or false)", l, c);
				return Value::Bool(line == "true");
			}
			else if (targetType == ValueType::LIST || targetType == ValueType::SET || targetType == ValueType::RANGE)
				throw TypeError("Complex type input not fully supported yet", l, c);
		}
		return Value::String(line);
	}),
		false);
}

void registerFfiRuntime(Interpreter &in); // src/ffi_call.cpp
void Interpreter::registerStdLib() {
	registerIoModules();
	registerTimeModule();
#if YLANG_WITH_SERIAL
	registerSerialModule();
#endif
#if YLANG_WITH_EVENTS
	registerEventsModule();
#endif
	registerMathModules();
#if YLANG_WITH_REGEX
	registerRegexModule();
#endif
	registerStdlib2Modules();
#if YLANG_WITH_JSON
	registerJsonModule();
#endif
	registerBuiltins();
	registerConcurrency(*env);
	registerExtBuiltins(*this);
#if YLANG_WITH_FFI
	registerFfi();
	registerFfiRuntime(*this);
#endif
}
