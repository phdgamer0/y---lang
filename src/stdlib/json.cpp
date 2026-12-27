// Stdlib 2 (D176): the Json module; the text is read by yyjson (D212). Json.parse(text) -> json (dict / list / str / int / float / bool / None), Json.stringify(value, indent = 0) -> text.
#include "ylang/fixed.hpp"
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
Value jsonScalar(yyjson_val *j) {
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
	default: return Value::None();
	}
}
// Lists and dicts are filled in place (Value::List / Value::Dict would copy every element), with a stack of open containers
// instead of recursion: a native task has a 64 KB stack.
Value jsonValue(yyjson_val *root, int l, int c) {
	struct Open {
		HeapObject *to;
		bool dict;
		yyjson_arr_iter arr;
		yyjson_obj_iter obj;
	};
	vector<Open> open;
	auto put = [&](Value &slot, yyjson_val *j) {
		if (!yyjson_is_ctn(j)) { slot = jsonScalar(j); return; }
		if (open.size() >= maxDepth) throw ValueError("Json.parse: nesting deeper than 512", l, c);
		Open o{};
		o.dict = yyjson_is_obj(j);
		if (o.dict) {
			slot = Value::Dict({});
			static_cast<DictObject *>(slot.ref.get())->items.reserve(yyjson_obj_size(j));
			o.obj = yyjson_obj_iter_with(j);
		} else {
			slot = Value::List();
			static_cast<ListObject *>(slot.ref.get())->elements.reserve(yyjson_arr_size(j));
			o.arr = yyjson_arr_iter_with(j);
		}
		o.to = slot.ref.get();
		open.push_back(o);
	};
	Value out;
	put(out, root);
	while (!open.empty()) {
		Open &o = open.back(); // put may move it: not used after
		yyjson_val *j = o.dict ? yyjson_obj_iter_next(&o.obj) : yyjson_arr_iter_next(&o.arr);
		if (!j) open.pop_back();
		else if (o.dict) put(static_cast<DictObject *>(o.to)->items[jsonScalar(j)], yyjson_obj_iter_get_val(j)); // a key given twice: the last value
		else {
			auto &el = static_cast<ListObject *>(o.to)->elements;
			el.push_back(Value());
			put(el.back(), j);
		}
	}
	return out;
}
Value jsonParse(const string &text, int l, int c) {
	yyjson_read_err err;
	std::unique_ptr<yyjson_doc, void (*)(yyjson_doc *)> doc(
		yyjson_read_opts(const_cast<char *>(text.data()), text.size(), YYJSON_READ_BIGNUM_AS_RAW, nullptr, &err), yyjson_doc_free);
	if (!doc) badText(text.empty() || err.code == YYJSON_READ_ERROR_EMPTY_CONTENT ? "the text is empty" : err.msg, err.pos, l, c);
	int before = g_hot.gcAllocCount;
	Value v = jsonValue(yyjson_doc_get_root(doc.get()), l, c);
	// the new values hold no cycle: at full weight every big parse would start a collection that marks all of them for nothing.
	// Not zero: a program may tie them into cycles later.
	g_hot.gcAllocCount = before + (g_hot.gcAllocCount - before) / 4;
	return v;
}
void jsonScalarText(const Value &v, string &o, int l, int c) {
	switch (v.type) {
	case ValueType::NONE: o += "null"; return;
	case ValueType::BOOL: o += v.asBool() ? "true" : "false"; return;
	case ValueType::INT: {
		char b[24];
		o.append(b, std::to_chars(b, b + sizeof b, v.iVal).ptr);
		return;
	}
	case ValueType::BIGINT: o += valueToString(v); return;
	case ValueType::FIXED: // int8 .. uint64, byte, float32, float64: written as the int / float with the same value
		if (fwKind(v) == FW_PTR) throw TypeError("Json.stringify: " + nativeTypeName(v) + " has no JSON form", l, c);
		if (fwIsFloat(fwKind(v)) && !std::isfinite(v.fVal)) throw ValueError("Json.stringify: nan and inf have no JSON form", l, c);
		o += fixedToString(v);
		return;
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
	default: throw TypeError("Json.stringify: " + nativeTypeName(v) + " has no JSON form", l, c);
	}
}
void jsonWrite(const Value &root, string &o, int indent, int l, int c) {
	struct Open {
		const Value *next, *end;			  // a list or tuple
		ValueMap::const_iterator entry, last; // a dict
		bool dict, first;
	};
	vector<Open> open; // instead of recursion, as in jsonValue
	auto nl = [&] {
		if (indent > 0) {
			o += '\n';
			o.append(open.size() * (size_t)indent, ' ');
		}
	};
	auto put = [&](const Value &v) {
		if (v.type != ValueType::LIST && v.type != ValueType::TUPLE && v.type != ValueType::DICT) return jsonScalarText(v, o, l, c);
		if (open.size() > maxDepth) throw ValueError("Json.stringify: nesting deeper than 512", l, c);
		Open w{};
		w.first = true;
		w.dict = v.type == ValueType::DICT;
		if (w.dict) {
			const ValueMap &items = static_cast<DictObject *>(v.ref.get())->items;
			w.entry = items.begin();
			w.last = items.end();
		} else {
			const vector<Value> &el = v.type == ValueType::LIST ? static_cast<ListObject *>(v.ref.get())->elements : static_cast<TupleObject *>(v.ref.get())->elements;
			w.next = el.data();
			w.end = w.next + el.size();
		}
		o += w.dict ? '{' : '[';
		open.push_back(w);
	};
	put(root);
	while (!open.empty()) {
		Open &w = open.back(); // put may move it: not used after
		if (w.dict ? w.entry == w.last : w.next == w.end) {
			const bool dict = w.dict, empty = w.first;
			open.pop_back();
			if (!empty) nl();
			o += dict ? '}' : ']';
			continue;
		}
		if (!w.first) o += ',';
		w.first = false;
		if (w.dict && w.entry->first.type != ValueType::STRING) throw TypeError("Json.stringify: dict keys must be strings", l, c);
		nl();
		if (!w.dict) { put(*w.next++); continue; }
		jsonScalarText(w.entry->first, o, l, c);
		o += indent > 0 ? ": " : ":";
		const Value &v = w.entry->second;
		++w.entry;
		put(v);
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
			jsonWrite(a[0], o, a.size() > 1 ? (int)std::max(0LL, (long long)a[1].asInt()) : 0, l, c);
			return Value::String(o);
		}, "value:a, ?indent:i");
		Value modVal;
		modVal.type = ValueType::CLASS;
		modVal.ref = ns;
		if (symbols.empty()) env->set("Json", modVal, true, true);
	};
}
