// Stdlib 2 (D176): the Json module. Json.parse(text) -> json (dict / list / str / int / float / bool / None), Json.stringify(value, indent = 0) -> text.
#include "ylang/vm.hpp"
#include "objects.hpp"
#include "types.hpp"
#include "ylang/stdlib_args.hpp"
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using std::string;
using std::vector;

namespace {
struct JsonReader {
	const string &s;
	size_t i;
	int l, c;
	[[noreturn]] void bad(const string &what) { throw ValueError("Json.parse: " + what + " at position " + std::to_string(i), l, c); }
	void ws() {
		while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++;
	}
	static void utf8(string &o, unsigned cp) {
		if (cp < 0x80) o += (char)cp;
		else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 63)); }
		else if (cp < 0x10000) { o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 63)); o += (char)(0x80 | (cp & 63)); }
		else { o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 63)); o += (char)(0x80 | ((cp >> 6) & 63)); o += (char)(0x80 | (cp & 63)); }
	}
	unsigned hex4() {
		if (i + 4 > s.size()) bad("short \\u escape");
		unsigned v = 0;
		for (int k = 0; k < 4; k++) {
			char ch = s[i++];
			int d = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
			if (d < 0) bad("bad \\u escape");
			v = v * 16 + (unsigned)d;
		}
		return v;
	}
	string str() {
		i++; // the opening quote
		string o;
		while (true) {
			if (i >= s.size()) bad("unterminated string");
			char ch = s[i++];
			if (ch == '"') return o;
			if ((unsigned char)ch < 0x20) bad("control character in string");
			if (ch != '\\') { o += ch; continue; }
			if (i >= s.size()) bad("unterminated string");
			char e = s[i++];
			switch (e) {
			case '"': o += '"'; break;
			case '\\': o += '\\'; break;
			case '/': o += '/'; break;
			case 'b': o += '\b'; break;
			case 'f': o += '\f'; break;
			case 'n': o += '\n'; break;
			case 'r': o += '\r'; break;
			case 't': o += '\t'; break;
			case 'u': {
				unsigned cp = hex4();
				if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < s.size() && s[i] == '\\' && s[i + 1] == 'u') {
					i += 2;
					unsigned lo = hex4();
					cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
				}
				utf8(o, cp);
				break;
			}
			default: bad("bad escape");
			}
		}
	}
	Value value(int depth) {
		if (depth > 512) bad("nesting deeper than 512");
		ws();
		if (i >= s.size()) bad("unexpected end");
		char ch = s[i];
		if (ch == '{') {
			i++;
			ValueMap m;
			ws();
			if (i < s.size() && s[i] == '}') { i++; return Value::Dict(m); }
			while (true) {
				ws();
				if (i >= s.size() || s[i] != '"') bad("expected a string key");
				string k = str();
				ws();
				if (i >= s.size() || s[i] != ':') bad("expected ':'");
				i++;
				m[Value::String(k)] = value(depth + 1);
				ws();
				if (i < s.size() && s[i] == ',') { i++; continue; }
				if (i < s.size() && s[i] == '}') { i++; return Value::Dict(m); }
				bad("expected ',' or '}'");
			}
		}
		if (ch == '[') {
			i++;
			vector<Value> v;
			ws();
			if (i < s.size() && s[i] == ']') { i++; return Value::List(v); }
			while (true) {
				v.push_back(value(depth + 1));
				ws();
				if (i < s.size() && s[i] == ',') { i++; continue; }
				if (i < s.size() && s[i] == ']') { i++; return Value::List(v); }
				bad("expected ',' or ']'");
			}
		}
		if (ch == '"') return Value::String(str());
		if (s.compare(i, 4, "true") == 0) { i += 4; return Value::Bool(true); }
		if (s.compare(i, 5, "false") == 0) { i += 5; return Value::Bool(false); }
		if (s.compare(i, 4, "null") == 0) { i += 4; return Value::None(); }
		size_t st = i;
		bool flt = false;
		if (i < s.size() && s[i] == '-') i++;
		while (i < s.size() && (isdigit((unsigned char)s[i]) || s[i] == '.' || s[i] == 'e' || s[i] == 'E' || s[i] == '+' || s[i] == '-')) {
			if (!isdigit((unsigned char)s[i])) flt = true;
			i++;
		}
		if (i == st || (i == st + 1 && s[st] == '-')) bad("unexpected character");
		string t = s.substr(st, i - st);
		errno = 0;
		char *end = nullptr;
		if (!flt) {
			long long n = std::strtoll(t.c_str(), &end, 10);
			if (errno == 0 && *end == 0) return Value::Int(n);
		}
		errno = 0;
		double d = std::strtod(t.c_str(), &end);
		if (*end != 0) { i = st; bad("bad number"); }
		return Value::Float(d);
	}
};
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
	case ValueType::INT: o += std::to_string(v.iVal); return;
	case ValueType::FLOAT:
		if (!std::isfinite(v.asFloat())) throw ValueError("Json.stringify: nan and inf have no JSON form", l, c);
		o += formatNumber(v.asFloat());
		return;
	case ValueType::STRING: {
		o += '"';
		for (unsigned char ch : v.asString()) {
			if (ch == '"') o += "\\\"";
			else if (ch == '\\') o += "\\\\";
			else if (ch == '\n') o += "\\n";
			else if (ch == '\r') o += "\\r";
			else if (ch == '\t') o += "\\t";
			else if (ch < 0x20) {
				char b[8];
				snprintf(b, sizeof b, "\\u%04x", ch);
				o += b;
			} else o += (char)ch;
		}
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
			string text = a[0].asString();
			JsonReader r{text, 0, l, c};
			Value v = r.value(0);
			r.ws();
			if (r.i != text.size()) r.bad("extra text after the value");
			return v;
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
