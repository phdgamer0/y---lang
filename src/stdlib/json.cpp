// Stdlib 2 (D176): the Json module; the text is read by yyjson (D212). Json.parse(text) -> json (dict / list / str / int / float / bool / None), Json.stringify(value, indent = 0) -> text.
#include "ylang/vm.hpp"
#include "objects.hpp"
#include "types.hpp"
#include "ylang/stdlib_args.hpp"
#define yyjson_api // built into this library, not exported: an external library may bring its own copy
#include "../third_party/yyjson/yyjson.h"
#include <algorithm>
#include <charconv>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

using std::string;
using std::vector;

namespace {
constexpr int maxDepth = 512;
[[noreturn]] void badText(const string &what, size_t at, int l, int c) { throw ValueError("Json.parse: " + what + " at position " + std::to_string(at), l, c); }
// lists and dicts are filled in place: Value::List / Value::Dict would copy every element
Value jsonValue(yyjson_val *j, int depth, int l, int c) {
	switch (yyjson_get_type(j)) {
	case YYJSON_TYPE_BOOL: return Value::Bool(yyjson_get_bool(j));
	case YYJSON_TYPE_NUM:
		if (yyjson_is_real(j)) return Value::Float(yyjson_get_real(j));
		if (yyjson_is_uint(j) && yyjson_get_uint(j) > (uint64_t)LLONG_MAX) return Value::BigInt(std::to_string(yyjson_get_uint(j)));
		return Value::Int(yyjson_get_sint(j)); // one beyond 64 bits comes as raw text
	case YYJSON_TYPE_RAW: { // a number that fits neither an int nor a float
		string t(yyjson_get_raw(j), yyjson_get_len(j));
		if (t.find_first_of(".eE") == string::npos) return Value::BigInt(t);
		return Value::Float(std::strtod(t.c_str(), nullptr));
	}
	case YYJSON_TYPE_STR: {
		Value v = Value::String("");
		static_cast<StringObject *>(v.ref.get())->value.assign(yyjson_get_str(j), yyjson_get_len(j));
		return v;
	}
	case YYJSON_TYPE_ARR: {
		if (depth >= maxDepth) throw ValueError("Json.parse: nesting deeper than 512", l, c);
		Value v = Value::List();
		auto &el = static_cast<ListObject *>(v.ref.get())->elements;
		el.reserve(yyjson_arr_size(j));
		yyjson_arr_iter it = yyjson_arr_iter_with(j);
		while (yyjson_val *e = yyjson_arr_iter_next(&it)) el.push_back(jsonValue(e, depth + 1, l, c));
		return v;
	}
	case YYJSON_TYPE_OBJ: {
		if (depth >= maxDepth) throw ValueError("Json.parse: nesting deeper than 512", l, c);
		Value v = Value::Dict({});
		auto &items = static_cast<DictObject *>(v.ref.get())->items;
		items.reserve(yyjson_obj_size(j));
		yyjson_obj_iter it = yyjson_obj_iter_with(j);
		while (yyjson_val *k = yyjson_obj_iter_next(&it)) items[jsonValue(k, depth + 1, l, c)] = jsonValue(yyjson_obj_iter_get_val(k), depth + 1, l, c); // a key given twice: the last value
		return v;
	}
	default: return Value::None();
	}
}
Value jsonParse(const string &text, int l, int c) {
	yyjson_read_err err;
	std::unique_ptr<yyjson_doc, void (*)(yyjson_doc *)> doc(
		yyjson_read_opts(const_cast<char *>(text.data()), text.size(), YYJSON_READ_BIGNUM_AS_RAW, nullptr, &err), yyjson_doc_free);
	if (!doc) badText(text.empty() || err.code == YYJSON_READ_ERROR_EMPTY_CONTENT ? "the text is empty" : err.msg, err.pos, l, c);
	int before = g_hot.gcAllocCount;
	Value v = jsonValue(yyjson_doc_get_root(doc.get()), 0, l, c);
	// the new values hold no cycle: at full weight every big parse would start a collection that marks all of them for nothing.
	// Not zero: a program may tie them into cycles later.
	g_hot.gcAllocCount = before + (g_hot.gcAllocCount - before) / 4;
	return v;
}
void jsonWrite(const Value &v, string &o, int indent, int depth, int l, int c) {
	auto nl = [&](int d) {
		if (indent > 0) {
			o += '\n';
			o.append((size_t)(d * indent), ' ');
		}
	};
	switch (v.type) {
	case ValueType::NONE: o += "null"; return;
	case ValueType::BOOL: o += v.asBool() ? "true" : "false"; return;
	case ValueType::INT: {
		char b[24];
		o.append(b, std::to_chars(b, b + sizeof b, v.iVal).ptr);
		return;
	}
	case ValueType::BIGINT: o += valueToString(v); return;
	case ValueType::FLOAT:
		if (!std::isfinite(v.asFloat())) throw ValueError("Json.stringify: nan and inf have no JSON form", l, c);
		o += formatNumber(v.asFloat());
		return;
	case ValueType::STRING: {
		const string &t = static_cast<StringObject *>(v.ref.get())->value;
		o += '"';
		size_t from = 0; // the text between two escapes is copied as one piece
		for (size_t k = 0; k < t.size(); k++) {
			unsigned char ch = (unsigned char)t[k];
			if (ch >= 0x20 && ch != '"' && ch != '\\') continue;
			o.append(t, from, k - from);
			from = k + 1;
			if (ch == '"') o += "\\\"";
			else if (ch == '\\') o += "\\\\";
			else if (ch == '\n') o += "\\n";
			else if (ch == '\r') o += "\\r";
			else if (ch == '\t') o += "\\t";
			else {
				char b[8];
				snprintf(b, sizeof b, "\\u%04x", ch);
				o += b;
			}
		}
		o.append(t, from, string::npos);
		o += '"';
		return;
	}
	case ValueType::LIST:
	case ValueType::TUPLE: {
		const auto &el = v.type == ValueType::LIST ? static_cast<ListObject *>(v.ref.get())->elements : static_cast<TupleObject *>(v.ref.get())->elements;
		if (depth > 512) throw ValueError("Json.stringify: nesting deeper than 512", l, c);
		o += '[';
		for (size_t k = 0; k < el.size(); k++) {
			if (k) o += ',';
			nl(depth + 1);
			jsonWrite(el[k], o, indent, depth + 1, l, c);
		}
		if (!el.empty()) nl(depth);
		o += ']';
		return;
	}
	case ValueType::DICT: {
		auto &items = static_cast<DictObject *>(v.ref.get())->items;
		if (depth > 512) throw ValueError("Json.stringify: nesting deeper than 512", l, c);
		o += '{';
		bool first = true;
		for (auto &kv : items) {
			if (kv.first.type != ValueType::STRING) throw TypeError("Json.stringify: dict keys must be strings", l, c);
			if (!first) o += ',';
			first = false;
			nl(depth + 1);
			jsonWrite(kv.first, o, indent, depth + 1, l, c);
			o += indent > 0 ? ": " : ":";
			jsonWrite(kv.second, o, indent, depth + 1, l, c);
		}
		if (!first) nl(depth);
		o += '}';
		return;
	}
	default: throw TypeError("Json.stringify: " + nativeTypeName(v) + " has no JSON form", l, c);
	}
}
} // namespace

void Interpreter::registerJsonModule() {
	modules["Json"] = [](std::shared_ptr<Env> env, const vector<string> &symbols) {
		auto ns = std::make_shared<ClassObject>("Json");
		ns->mro.push_back(ns.get());
		auto define = [&](const string &fn, NativeFunc f, const char *spec) {
			f = guardNative("Json." + fn, spec, f);
			ns->staticFields[fn] = Value::Native(f);
			if (symbols.size() == 1 && symbols[0] == "*") {
				env->set(fn, Value::Native(f), true);
				return;
			}
			for (const auto &s : symbols)
				if (s == fn) {
					env->set(fn, Value::Native(f), true);
					break;
				}
		};
		define("parse", [](const vector<Value> &a, int l, int c) {
			return jsonParse(static_cast<StringObject *>(a[0].ref.get())->value, l, c);
		}, "text:s");
		define("stringify", [](const vector<Value> &a, int l, int c) {
			string o;
			jsonWrite(a[0], o, a.size() > 1 ? (int)std::max(0LL, (long long)a[1].asInt()) : 0, 0, l, c);
			return Value::String(o);
		}, "value:a, ?indent:i");
		Value modVal;
		modVal.type = ValueType::CLASS;
		modVal.ref = ns;
		if (symbols.empty()) env->set("Json", modVal, true, true);
	};
}
