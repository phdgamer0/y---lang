#pragma once
#ifdef YLANG_HOST_TABLE
#error "not for libraries: the helpers of ymm's own built-in functions"
#endif
#ifndef YLANG_STDLIB_ARGS_HPP
#define YLANG_STDLIB_ARGS_HPP
// Argument checks for the native standard-library functions (Os, Time, Random, ...).
// A spec lists the parameters: "path:s, ?recursive:b". Types: s string, i integer, n number, b bool, a anything;
// a leading `?` makes the parameter optional. A wrong count or type throws instead of reading past args.
#include "fixed.hpp"
#include "errors.hpp"
#include "objects.hpp"

struct NativeParam {
	std::string name;
	char type;
	bool optional;
};

inline std::string nativeTypeName(const Value &v) {
	switch (v.type) {
	case ValueType::INT: return "int()";
	case ValueType::FIXED: return "a fixed-width number";
	case ValueType::FLOAT: return "float()";
	case ValueType::BOOL: return "bool()";
	case ValueType::STRING: return "string()";
	case ValueType::LIST: return "list()";
	case ValueType::TUPLE: return "tuple()";
	case ValueType::SET: return "set()";
	case ValueType::DICT: return "dict()";
	case ValueType::NONE: return "None";
	case ValueType::FUNCTION:
	case ValueType::NATIVE_FUNCTION: return "function";
	default: return "a value of another type";
	}
}

// a call with `%name = value` that was not bound to positions before it got here (a native build of a non-strict file binds the good ones): the error the VM raises for it (src/stdlib/builtins.cpp)
[[noreturn]] void namedArgFail(const std::string &fn, const std::vector<Value> &args, const std::string &usage, int line, int col);

// wraps f so that the arguments are checked against spec first
inline NativeFunc guardNative(const std::string &fn, const std::string &spec, NativeFunc f) {
	auto params = std::make_shared<std::vector<NativeParam>>();
	std::string usage;
	size_t at = 0;
	while (at < spec.size()) {
		size_t end = spec.find(',', at);
		std::string item = spec.substr(at, end == std::string::npos ? std::string::npos : end - at);
		at = end == std::string::npos ? spec.size() : end + 1;
		size_t b = item.find_first_not_of(' ');
		if (b == std::string::npos)
			continue;
		item = item.substr(b);
		bool optional = item[0] == '?';
		if (optional)
			item = item.substr(1);
		size_t colon = item.find(':');
		params->push_back({item.substr(0, colon), item[colon + 1], optional});
		usage += (usage.empty() ? "" : ", ") + std::string(optional ? "[" : "") + params->back().name + (optional ? "]" : "");
	}
	NativeFunc core = [=](const std::vector<Value> &args, int l, int c) {
		for (const auto &a : args) // `f(x, name = 1)` reaches a native as a pair object, which no spec type matches
			if (isKwPack(a))
				namedArgFail(fn, args, usage, l, c);
		for (size_t i = 0; i < params->size(); i++) {
			const NativeParam &p = (*params)[i];
			if (i >= args.size()) {
				if (p.optional)
					break;
				throw MissingArgumentError(fn + "() is missing the argument '" + p.name + "'", l, c).help("usage: " + fn + "(" + usage + ")");
			}
			const Value &a = args[i];
			bool ok = true;
			const char *want = "a value";
			switch (p.type) {
			case 's': ok = a.type == ValueType::STRING; want = "a string"; break;
			case 'y': ok = a.type == ValueType::STRING || a.type == ValueType::BYTES; want = "a string or bytes"; break; // text or the bytes of a value
			case 'i': ok = a.type == ValueType::INT; want = "an integer"; break;
			case 'n': ok = a.type == ValueType::INT || a.type == ValueType::FLOAT || a.type == ValueType::BIGINT; want = "a number"; break;
			case 'b': ok = a.type == ValueType::BOOL; want = "a bool"; break;
			default: break;
			}
			if (!ok)
				throw TypeError(fn + "() needs " + want + " for '" + p.name + "', got " + nativeTypeName(a), l, c).help("usage: " + fn + "(" + usage + ")");
		}
		if (args.size() > params->size())
			throw TooManyArgumentsError(fn + "() takes " + (params->empty() ? std::string("no arguments") : "at most " + std::to_string(params->size()) + " argument" + (params->size() == 1 ? "" : "s")) + ", got " + std::to_string(args.size()), l, c)
				.help("usage: " + fn + "(" + usage + ")");
		return f(args, l, c);
	};
	return [core, fn](const std::vector<Value> &args, int l, int c) { // a fixed-width argument: see fixedAwareCall
		for (const auto &a : args)
			if (a.type == ValueType::FIXED)
				return fixedAwareCall(fn, args, core, l, c);
		return core(args, l, c);
	};
}
#endif
