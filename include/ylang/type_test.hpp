// `x is int` / `x is not list`: the type test shared by the VM and the old native backend.
// A bare built-in type name after `is` / `is not` is a type, never a value (the compiler checks the name, not scope).
#ifndef YLANG_TYPE_TEST_HPP
#define YLANG_TYPE_TEST_HPP
#include "objects.hpp"
#include <cstring>
#include "fixed.hpp"

namespace ylang_tt {
inline bool isTypeName(const std::string &n) {
	static const char *names[] = {"int", "float", "str", "string", "bool", "bigint", "list", "dict", "set", "tuple", "vector", "range", "bytes", "int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64", "byte", "float32", "float64", "ptr"};
	for (auto *s : names)
		if (n == s)
			return true;
	return false;
}
bool valueIsSpecText(const Value &v, const char *spec); // generics 6: `x is list[int]`: the tag is the canonical text of the type (`list()[int()]`); true when x is such a list and every element fits (src/vm_ops.cpp)
// tag: a type name, optionally prefixed with '!' (is not); or the text of a collection type with element types
inline bool valueIsType(const Value &v0, const std::string &tag) {
	bool neg = !tag.empty() && tag[0] == '!';
	const char *t = tag.c_str() + (neg ? 1 : 0);
	const Value &v = (v0.type == ValueType::REFERENCE && v0.get_ptr_safe()) ? *v0.get_ptr_safe() : v0;
	if (std::strchr(t, '[')) return valueIsSpecText(v, t) != neg;
	bool r = false;
	switch (v.type) {
	case ValueType::INT: r = !std::strcmp(t, "int"); break;
	case ValueType::BIGINT: r = !std::strcmp(t, "int") || !std::strcmp(t, "bigint"); break;
	case ValueType::FLOAT: r = !std::strcmp(t, "float"); break;
	case ValueType::STRING: r = !std::strcmp(t, "str") || !std::strcmp(t, "string"); break;
	case ValueType::BOOL: r = !std::strcmp(t, "bool"); break;
	case ValueType::LIST: r = !std::strcmp(t, "list"); break;
	case ValueType::DICT: r = !std::strcmp(t, "dict"); break;
	case ValueType::SET: r = !std::strcmp(t, "set"); break;
	case ValueType::TUPLE: r = !std::strcmp(t, "tuple"); break;
	case ValueType::VECTOR: r = !std::strcmp(t, "vector"); break;
	case ValueType::RANGE: r = !std::strcmp(t, "range"); break;
	case ValueType::BYTES: r = !std::strcmp(t, "bytes"); break;
	case ValueType::FIXED: r = fwFromName(t) == fwKind(v); break;
	default: break;
	}
	return r != neg;
}
} // namespace ylang_tt
#endif
