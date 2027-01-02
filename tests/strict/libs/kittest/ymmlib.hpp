// ymmlib.hpp: one way to write a y-- library.
// A function is declared once with parameter names, types (strict-mode type syntax) and a doc line. From that
// one declaration come: the argument guard at run time, the description file for the language server and the
// strict checker (YMM_LIB_DESCRIBE=<folder> writes <Module>.json when the library loads), and the binding.
// A class can own a C resource: it is released by close(), by `delete`, or when the last reference dies.
#pragma once
#ifndef YLANG_LIBRARY
#define YLANG_LIBRARY // before the headers of ymm: on Windows they then take ymm's functions and variables from its table
#endif
#include "ylang/vm.hpp"
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#ifndef YMMLIB_DEFAULT_VERSION
#ifdef YLIB_VERSION
#define YMMLIB_DEFAULT_VERSION YLIB_VERSION
#else
#define YMMLIB_DEFAULT_VERSION "0.0.0"
#endif
#endif

namespace ymmlib {

struct Param {
	std::string name; // a trailing '?' marks an optional parameter
	std::string type; // int float num str bool bigint any list[T] dict[K, V] set[T] tuple vector function ClassName, A | B
	// a name starting with '*' (only the last parameter) takes any number of arguments of the type, none included
	// a name starting with '@' is a reference out-parameter (`f(@out)`): the function assigns through the reference; the
	// argument is not type-checked here, and the description marks it "ref": true
	// a name starting with '%' (after all others) is an entry of the options dict, the last ordinary parameter: `{"%width", "int"}` lets a call say
	// `f(x, %width = 3)` for `f(x, {"width": 3})`. The function finds it in the dict either way; always optional, given by name only
};
inline bool isRefParam(const Param &p) { return !p.name.empty() && p.name[0] == '@'; }
inline bool isOption(const Param &p) { return !p.name.empty() && p.name[0] == '%'; }
inline std::string bareName(const Param &p) {
	std::string n = p.name;
	if (!n.empty() && (n[0] == '@' || n[0] == '*' || n[0] == '%')) n.erase(0, 1);
	if (!n.empty() && n.back() == '?') n.pop_back();
	return n;
}

// a parsed type: alternatives of (kind, element type)
struct Type {
	struct Alt {
		std::string base;
		std::shared_ptr<Type> elem; // list[T], set[T]: T
	};
	std::vector<Alt> alts;
	std::string text;
};

inline std::string trim(const std::string &s) {
	size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
	return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

inline Type parseType(const std::string &src) {
	Type t;
	t.text = trim(src);
	int depth = 0;
	std::string cur;
	auto flush = [&]() {
		std::string a = trim(cur);
		cur.clear();
		if (a.empty())
			return;
		Type::Alt alt;
		size_t br = a.find('[');
		alt.base = trim(a.substr(0, br));
		if (br != std::string::npos && (alt.base == "list" || alt.base == "set") && a.back() == ']')
			alt.elem = std::make_shared<Type>(parseType(a.substr(br + 1, a.size() - br - 2)));
		t.alts.push_back(alt);
	};
	for (char ch : t.text) {
		if (ch == '[' || ch == '(')
			depth++;
		if (ch == ']' || ch == ')')
			depth--;
		if (ch == '|' && depth == 0)
			flush();
		else
			cur += ch;
	}
	flush();
	return t;
}

inline const char *kindName(const Value &v) {
	switch (v.type) {
	case ValueType::NONE: return "None";
	case ValueType::INT: return "int";
	case ValueType::FLOAT: return "float";
	case ValueType::STRING: return "str";
	case ValueType::BOOL: return "bool";
	case ValueType::LIST: return "list";
	case ValueType::VECTOR: return "vector";
	case ValueType::BYTES: return "bytes";
	case ValueType::DICT: return "dict";
	case ValueType::BIGINT: return "bigint";
	case ValueType::TUPLE: return "tuple";
	case ValueType::SET: return "set";
	case ValueType::FUNCTION:
	case ValueType::NATIVE_FUNCTION:
	case ValueType::OVERLOAD: return "function";
	case ValueType::CLASS: return "class";
	case ValueType::INSTANCE: return "object";
	default: return "value";
	}
}

// enums made by libraries (Module::enumeration), by name: a parameter typed with an enum takes its members' values
inline std::unordered_map<std::string, ClassObject *> &enumTypes() {
	static auto *m = new std::unordered_map<std::string, ClassObject *>();
	return *m;
}
inline bool enumHas(ClassObject *e, const Value &v) {
	for (const auto &kv : e->staticFields)
		if (kv.second.type == v.type && ((v.type == ValueType::INT && kv.second.asInt() == v.asInt()) || (v.type == ValueType::STRING && kv.second.asString() == v.asString())))
			return true;
	return false;
}

// `json` (a parameter type): None, bool, int, bigint, float, str, a list of json, a dict with str keys and json values
inline bool jsonShaped(const Value &v) {
	switch (v.type) {
	case ValueType::NONE: case ValueType::BOOL: case ValueType::INT: case ValueType::BIGINT: case ValueType::FLOAT: case ValueType::STRING: return true;
	case ValueType::LIST:
		for (const auto &e : static_cast<ListObject *>(v.ref.get())->elements)
			if (!jsonShaped(e))
				return false;
		return true;
	case ValueType::DICT:
		for (const auto &kv : static_cast<DictObject *>(v.ref.get())->items)
			if (kv.first.type != ValueType::STRING || !jsonShaped(kv.second))
				return false;
		return true;
	default: return false;
	}
}

inline bool fits(const Value &v, const Type &t) {
	for (const auto &a : t.alts) {
		const std::string &b = a.base;
		if (b == "any")
			return true;
		if (b == "json") {
			if (jsonShaped(v))
				return true;
			continue;
		}
		if (b == "num" && (v.type == ValueType::INT || v.type == ValueType::FLOAT))
			return true;
		if (b == "float" && (v.type == ValueType::FLOAT || v.type == ValueType::INT)) // an int is accepted where a float is asked, as in the language
			return true;
		if (v.type == ValueType::INT || v.type == ValueType::STRING) {
			auto e = enumTypes().find(b);
			if (e != enumTypes().end()) {
				if (enumHas(e->second, v))
					return true;
				continue;
			}
		}
		if (v.type == ValueType::INSTANCE) {
			for (auto *k : static_cast<InstanceObject *>(v.ref.get())->klass->mro)
				if (k->name == b)
					return true;
			continue;
		}
		if (b != kindName(v))
			continue;
		if (a.elem && v.type == ValueType::LIST) {
			bool ok = true;
			for (const auto &e : static_cast<ListObject *>(v.ref.get())->elements)
				if (!fits(e, *a.elem)) {
					ok = false;
					break;
				}
			if (!ok)
				continue;
		}
		return true;
	}
	return false;
}

inline std::string typeOf(const Value &v) {
	return v.type == ValueType::INSTANCE ? static_cast<InstanceObject *>(v.ref.get())->klass->name : kindName(v);
}

// bytes travel as list[int] (0..255): y-- has no byte string, and a str may not hold every byte value
inline std::string bytesOf(const Value &v, const std::string &what, int l, int c) {
	std::string out;
	if (v.type == ValueType::BYTES) { // the built-in bytes: one copy
		const auto &d = static_cast<BytesObject *>(v.ref.get())->data;
		return std::string(d.begin(), d.end());
	}
	for (const auto &e : static_cast<ListObject *>(v.ref.get())->elements) {
		if (e.type != ValueType::INT || e.asInt() < 0 || e.asInt() > 255)
			throw ValueError(what + ": every element must be an int from 0 to 255", l, c);
		out += (char)e.asInt();
	}
	return out;
}
// the built-in `bytes` value (library results of type bytes)
inline Value bytesBuilt(const std::string &s) { return Value::Bytes(std::vector<uint8_t>(s.begin(), s.end())); }
inline Value bytesValue(const std::string &s) {
	std::vector<Value> v;
	v.reserve(s.size());
	for (unsigned char ch : s)
		v.push_back(Value::Int(ch));
	return Value::List(v);
}

class Class;

// flags given as one int, enum members, lists or tuples of them, or the rest of the arguments from index `from`
// (a '*' parameter): all ORed together
inline long long flagsOf(const Value &v, const std::string &what, int l, int c) {
	if (v.type == ValueType::NONE)
		return 0;
	if (v.type == ValueType::INT)
		return v.asInt();
	if (v.type == ValueType::BOOL)
		return v.asBool() ? 1 : 0;
	if (v.type == ValueType::LIST || v.type == ValueType::TUPLE) {
		const auto &e = v.type == ValueType::LIST ? (const std::vector<Value> &)static_cast<ListObject *>(v.ref.get())->elements : static_cast<TupleObject *>(v.ref.get())->elements;
		long long f = 0;
		for (const auto &x : e)
			f |= flagsOf(x, what, l, c);
		return f;
	}
	throw TypeError(what + ": flags are ints (enum members), or a list of them", l, c);
}

// the arguments of one call, already checked against the declaration
struct Args {
	const std::vector<Value> &all;
	size_t base; // index of the first user argument
	int line, col;
	Class *cls = nullptr;
	size_t size() const { return all.size() - base; }
	bool has(size_t i) const { return i < size() && all[base + i].type != ValueType::NONE; }
	const Value &v(size_t i) const { return all[base + i]; }
	long long i(size_t n) const { return v(n).asInt(); }
	double f(size_t n) const { return v(n).type == ValueType::INT ? (double)v(n).asInt() : v(n).asFloat(); }
	bool b(size_t n) const { return v(n).asBool(); }
	std::string s(size_t n) const { return v(n).asString(); }
	InstanceObject *self() const { return static_cast<InstanceObject *>(all[0].ref.get()); }
	long long flags(size_t from, const std::string &what = "flags") const {
		long long f = 0;
		for (size_t i = from; i < size(); i++)
			f |= flagsOf(v(i), what, line, col);
		return f;
	}
	template <class T> T *handle() const;                 // the resource of self; raises if it was closed
	template <class T> T *handle(size_t n, Class &c) const; // the resource of argument n, an object of class c
};

using Impl = std::function<Value(Args &)>;

struct Decl { // one callable, as written by the library author
	std::string name, ret, doc;
	std::vector<Param> params;
};
// One way to call a function whose result depends on its arguments: `m.fn("Twice", {{"x", "int | str"}}, "int | str", doc, impl).forms({{{{"x", "int"}}, "int"}, {{{"x", "str"}}, "str"}})`.
// The description lists the forms one by one, so a strict program gets the result type of the form it calls; the implementation (and the check of its arguments) is the one of fn().
// The parameters have the same names in the same places in every form.
struct Form {
	std::vector<Param> params;
	std::string ret;
};

inline std::string jsonStr(const std::string &s) {
	std::string o = "\"";
	for (char ch : s) {
		if (ch == '"' || ch == '\\')
			o += '\\', o += ch;
		else if (ch == '\n')
			o += "\\n";
		else if ((unsigned char)ch < 0x20)
			o += ' ';
		else
			o += ch;
	}
	return o + "\"";
}

inline std::string declJson(const Decl &d, const std::string &owner, bool isStatic = false) {
	std::string o = "{\"name\": " + jsonStr(d.name) + ", \"params\": [", row = "@" + owner + "." + d.name + "(";
	for (size_t i = 0; i < d.params.size(); i++) {
		const Param &p = d.params[i];
		bool var = !p.name.empty() && p.name[0] == '*';
		if (var) {
			o += std::string(i ? ", " : "") + "{\"name\": " + jsonStr(p.name.substr(1)) + ", \"type\": " + jsonStr(p.type) + ", \"optional\": true, \"variadic\": true}";
			row += std::string(i ? ", " : "") + "*" + p.name.substr(1) + ": " + p.type;
			continue;
		}
		bool opt = isOption(p) || (!p.name.empty() && p.name.back() == '?');
		if (isOption(p) && !isOption(d.params[i - 1])) row += ", *";
		o += std::string(i ? ", " : "") + "{\"name\": " + jsonStr(bareName(p)) + ", \"type\": " + jsonStr(p.type) + ", \"optional\": " + (opt ? "true" : "false") + (isRefParam(p) ? ", \"ref\": true" : "") + (isOption(p) ? ", \"named\": true" : "") + "}";
		row += std::string(i ? ", " : "") + bareName(p) + ": " + p.type + (opt ? "?" : "");
	}
	row += ") -> " + d.ret;
	return o + "], \"returns\": " + jsonStr(d.ret) + ", \"doc\": " + jsonStr(d.doc) + ", \"static\": " + (isStatic ? "true" : "false") + ", \"sig\": " + jsonStr(row) + "}";
}

// D211: `%name = value` arguments reach a library function as packs made by `__kwp` (a pair marked `pct`). They are bound to the parameter names declared
// here: the result is the positional argument list (a skipped optional parameter holds None). Returns false when no argument is a named one.
inline bool bindNamedArgs(const std::vector<Value> &a, size_t base, const std::vector<Param> &params, const std::vector<Param> &options, bool variadic, const std::string &full, std::vector<Value> &out, int l, int c) {
#if YLANG_ABI_VERSION >= 4
	auto isPct = [](const Value &v) { return v.type == ValueType::PAIRED && static_cast<PairedObject *>(v.ref.get())->pct; };
#else // an older ymm has no named arguments
	auto isPct = [](const Value &) { return false; };
#endif
	size_t k = base;
	while (k < a.size() && !isPct(a[k])) k++;
	if (k == a.size()) return false;
	out.assign(a.begin(), a.begin() + (long)base);
	std::vector<std::string> names;
	for (const auto &p : params) names.push_back(!p.name.empty() && p.name[0] == '*' ? p.name.substr(1) : bareName(p));
	std::vector<char> given(params.size(), 0);
	for (size_t i = 0; i < k - base && i < given.size(); i++) given[i] = 1;
	size_t high = k - base;
	std::vector<std::pair<Value, Value>> opts; // the options given by name
	std::vector<Value> slots(params.size());
	for (size_t i = 0; i < k - base && i < slots.size(); i++) slots[i] = a[base + i];
	for (size_t j = k; j < a.size(); j++) {
		if (!isPct(a[j])) throw ArgumentError(full + ": a positional argument cannot follow a named one", l, c);
		const auto &pr = static_cast<PairedObject *>(a[j].ref.get())->pairs[0];
		std::string nm = pr.first.asString();
		size_t idx = names.size();
		for (size_t q = 0; q < names.size(); q++)
			if (names[q] == nm) idx = q;
		bool option = false;
		for (const auto &p : options)
			if (bareName(p) == nm) {
				if (pr.second.type != ValueType::NONE && !fits(pr.second, parseType(p.type)))
					throw TypeError(full + ": '" + nm + "' must be " + p.type + ", got " + typeOf(pr.second), l, c);
				for (const auto &o : opts) if (o.first.asString() == nm) throw TooManyArgumentsError("Argument '" + nm + "' given twice", l, c);
				opts.push_back({pr.first, pr.second});
				option = true;
			}
		if (option) continue;
		if (idx == names.size()) {
			std::string have;
			for (const auto &p : options) names.push_back(bareName(p));
			for (auto &n : names) have += (have.empty() ? "" : ", ") + n;
			throw UnknownArgumentError("Unknown named argument '" + nm + "' for " + full + " (its parameters: " + have + ")", l, c);
		}
		if (variadic && idx + 1 == names.size()) throw ArgumentError(full + ": '" + nm + "' takes any number of values: pass them by position", l, c);
		if (given[idx]) throw TooManyArgumentsError("Argument '" + nm + "' given twice", l, c);
		given[idx] = 1;
		slots[idx] = pr.second;
		high = std::max(high, idx + 1);
	}
	if (!opts.empty()) { // they go into the options dict: a copy, the caller's own dict stays as it is
		const size_t at = params.size() - 1;
		Value d = Value::Dict({});
		auto &items = static_cast<DictObject *>(d.ref.get())->items;
		if (given[at] && slots[at].type == ValueType::DICT)
			for (const auto &kv : static_cast<DictObject *>(slots[at].ref.get())->items) items[kv.first] = kv.second;
		for (const auto &o : opts) {
			if (items.count(o.first)) throw TooManyArgumentsError("Argument '" + o.first.asString() + "' given twice", l, c);
			if (o.second.type != ValueType::NONE) items[o.first] = o.second;
		}
		slots[at] = d;
		given[at] = 1;
		high = params.size();
	}
	for (size_t i = 0; i < high; i++) {
		if (i >= slots.size() || (i < k - base && i + 1 == slots.size() && variadic)) { // the values of `*xs`
			out.push_back(a[base + i]);
			continue;
		}
		if (!given[i]) {
			if (params[i].name.back() != '?') throw MissingArgumentError(full + " needs '" + names[i] + "'", l, c);
			slots[i] = Value::None();
		}
		out.push_back(slots[i]);
	}
	for (size_t i = high; i < params.size(); i++)
		if (!given[i] && params[i].name.back() != '?' && params[i].name[0] != '*') throw MissingArgumentError(full + " needs '" + names[i] + "'", l, c);
	return true;
}

// wraps an implementation with the argument guard
inline NativeFunc guarded(const std::string &full, const Decl &d, Impl impl, Class *cls, bool method) {
	std::vector<Type> types;
	size_t required = 0;
	std::vector<Param> params, options;
	for (const auto &p : d.params) (isOption(p) ? options : params).push_back(p);
	bool variadic = !params.empty() && !params.back().name.empty() && params.back().name[0] == '*';
	for (const auto &p : params) {
		types.push_back(parseType(p.type));
		if ((p.name.empty() || p.name.back() != '?') && (p.name.empty() || p.name[0] != '*'))
			required = types.size(); // (an optional parameter in front of it is given as None, or left out by naming the later ones)
	}
	return [=](const std::vector<Value> &a0, int l, int c) -> Value {
		size_t base = 0;
		std::vector<Value> bound;
		const std::vector<Value> *src = &a0;
		if (a0.size() > (method ? 2u : 0u) && bindNamedArgs(a0, method ? 2 : 0, params, options, variadic, full, bound, l, c)) src = &bound;
		const std::vector<Value> &a = *src;
		if (method) {
			// a method arrives as (self, class, arguments...); a method taken as a value (`let f = o.m`) arrives without self
			if (a.size() < 2 || a[0].type != ValueType::INSTANCE || a[1].type != ValueType::CLASS)
				throw TypeError(full + " must be called on an object: obj." + d.name + "(...)", l, c);
			base = 2;
		}
		size_t n = a.size() - base;
		size_t fixed = variadic ? params.size() - 1 : params.size();
		if (n < required || (!variadic && n > params.size()))
			throw ArgumentError(full + " takes " + (variadic ? "at least " + std::to_string(required) : required == params.size() ? std::to_string(required) : std::to_string(required) + " to " + std::to_string(params.size())) + " argument(s), got " + std::to_string(n), l, c);
		for (size_t i = fixed; variadic && i < n; i++)
			if (!fits(a[base + i], types.back()))
				throw TypeError(full + ": argument " + std::to_string(i + 1) + " (" + params.back().name.substr(1) + ") must be " + types.back().text + ", got " + typeOf(a[base + i]), l, c);
		for (size_t i = 0; i < std::min(n, fixed); i++) {
			if (isRefParam(params[i]))
				continue;
			bool opt = params[i].name.back() == '?';
			if (opt && a[base + i].type == ValueType::NONE)
				continue;
			if (!fits(a[base + i], types[i]))
				throw TypeError(full + ": argument " + std::to_string(i + 1) + " '" + bareName(params[i]) + "' must be " + types[i].text + ", got " + typeOf(a[base + i]), l, c);
		}
		Args args{a, base, l, c, cls};
		return impl(args);
	};
}

// Calls a y-- function value from library code, on the thread that runs the program. The VM is not thread-safe:
// a library that works with other threads must bring the call back to the y-- thread before using this.
// An error raised by the function comes out as a C++ exception (LangError) and may be caught or let through.
class Caller {
	std::shared_ptr<Env> env;
	std::shared_ptr<Interpreter> interp; // method calls inside the function need one; a library has no host interpreter
  public:
	explicit Caller(std::shared_ptr<Env> e) : env(std::move(e)), interp(std::make_shared<Interpreter>()) { interp->env = env; }
	// the namespace of a module (a built-in one, or an installed library that wins over it) bound by the caller's interpreter: `call.module("Json")`, then its static
	// functions are in the class's staticFields. Raises ImportError when there is none.
	Value module(const std::string &name) const {
		auto scratch = std::make_shared<Env>();
		interp->resolveImport(name, {}, scratch);
		return scratch->get(name);
	}
	Value operator()(const Value &fn, const std::vector<Value> &args, int line, int col) const {
		Chunk chunk; // same shape the language uses for sort and reverse with a function
		chunk.write(OpCode::OP_CALL, line, col);
		chunk.write((uint8_t)args.size(), line, col);
		chunk.write(OpCode::OP_RETURN, line, col);
		VM vm;
		vm.globals = env;
		auto in = interp;
		vm.methodResolver = [in](MethodCallExpr *m) { return in->Resolve_methods(m); };
		vm.importResolver = [in](std::string lib, std::vector<std::string> sym, std::shared_ptr<Env> te) { in->resolveImport(lib, sym, te); };
		for (const auto &a : args)
			vm.stack.push_back(a);
		vm.stack.push_back(fn);
		vm.run(chunk);
		return vm.stack.empty() ? Value::None() : vm.stack.back();
	}
};

class Module;

class Class {
	friend class Module;
	friend struct Args;
	std::string module;
	std::vector<std::string> jsonMethods;
	Decl last; // the method declared last and the list it is in, for forms()
	std::vector<std::string> *lastIn = nullptr;
	std::string ctorJson = "null", doc;
	// The object holds only a ticket number, in a field no script can name; the pointer lives here. The VM runs
	// __destruct__ on a stand-in object that has the fields, so the object's address cannot be the key. A copy
	// (`$o`) shares the ticket: once either is closed the other reports "closed" instead of touching freed memory.
	// A class made with inherits() shares its parent's store, so the parent's methods find the child's handles.
	struct Store {
		std::function<void(void *)> release;
		std::unordered_map<long long, void *> handles;
		long long nextTicket = 1;
	};
	std::shared_ptr<Store> store = std::make_shared<Store>();
	static constexpr const char *slot = " handle";

	long long ticketOf(InstanceObject *o) const {
		auto f = o->fields.find(slot);
		return f == o->fields.end() ? 0 : f->second.asInt();
	}
	void give(InstanceObject *o, void *p) {
		store->handles[store->nextTicket] = p;
		o->fields[slot] = Value::Int(store->nextTicket++);
	}
	void closeOf(InstanceObject *o) {
		auto it = store->handles.find(ticketOf(o));
		if (it == store->handles.end())
			return;
		void *p = it->second;
		store->handles.erase(it);
		if (p && store->release)
			store->release(p);
	}

  public:
	std::shared_ptr<ClassObject> klass;
	Class(const std::string &mod, const std::string &name, const std::string &d) : module(mod), doc(d), klass(std::make_shared<ClassObject>(name)) {}
	const std::string &name() const { return klass->name; }

	// this class is a kind of parent: it has the parent's methods (its own win), passes where the parent is
	// asked, and shares the parent's resource store and release function. Call before anything else.
	Class &inherits(Class &parent) {
		store = parent.store;
		klass->mro.resize(1);
		for (auto *k : parent.klass->mro)
			klass->mro.push_back(k);
		Value pv;
		pv.type = ValueType::CLASS;
		pv.ref = parent.klass;
		klass->parents.push_back(pv);
		parentName = parent.name();
		return *this;
	}
	std::string parentName;

	// the class owns a C resource: `release` runs once, from close(), `delete`, or the death of the last reference
	Class &resource(std::function<void(void *)> rel) {
		store->release = std::move(rel);
		auto closer = [this](const std::vector<Value> &a, int, int) -> Value {
			if (!a.empty() && a[0].type == ValueType::INSTANCE)
				closeOf(static_cast<InstanceObject *>(a[0].ref.get()));
			return Value::None();
		};
		klass->methods["__destruct__"] = ClassObject::MethodInfo{Value::Native(closer), AccessLevel::PUBLIC};
		method("close", {}, "None", "Release the resource now. Safe to call twice.", [this](Args &a) { closeOf(a.self()); return Value::None(); });
		method("closed", {}, "bool", "True once the resource was released.", [this](Args &a) { return Value::Bool(!store->handles.count(ticketOf(a.self()))); });
		return *this;
	}
	// constructor: the implementation returns the resource (or nullptr for a class without one) and may set fields on a.self()
	Class &ctor(std::vector<Param> params, const std::string &d, std::function<void *(Args &)> impl) {
		Decl decl{klass->name, klass->name, d, params};
		ctorJson = declJson(decl, module);
		Decl inner{"__construct__", klass->name, d, params};
		klass->methods["__construct__"] = ClassObject::MethodInfo{Value::Native(guarded(module + "." + klass->name, inner, [this, impl](Args &a) {
			void *p = impl(a);
			if (p)
				give(a.self(), p);
			return a.all[0];
		}, this, true)), AccessLevel::PUBLIC};
		return *this;
	}
	// a function called on the class itself (Texture.from_image(img)): it gets only its arguments
	Class &staticFn(const std::string &n, std::vector<Param> params, const std::string &ret, const std::string &d, Impl impl) {
		Decl decl{n, ret, d, params};
		last = decl, lastIn = &jsonStatics;
		jsonStatics.push_back(declJson(decl, module + "." + klass->name, true));
		klass->staticFields[n] = Value::Native(guarded(module + "." + klass->name + "." + n, decl, impl, this, false));
		return *this;
	}
	// a constant of the class (Color.RED, Vector2.ZERO)
	Class &constant(const std::string &n, const Value &v, const std::string &type, const std::string &d) {
		jsonConstants.push_back("{\"name\": " + jsonStr(n) + ", \"type\": " + jsonStr(type) + ", \"doc\": " + jsonStr(d) + "}");
		klass->staticFields[n] = v;
		return *this;
	}
	std::vector<std::string> jsonStatics, jsonConstants, jsonProperties;
	// a field of the object that the constructor (or a method) sets on a.self(): described for the checker and the
	// language server; `readonly` says a program must not assign it
	Class &property(const std::string &n, const std::string &type, const std::string &d, bool readonly = false) {
		jsonProperties.push_back("{\"name\": " + jsonStr(n) + ", \"type\": " + jsonStr(type) + ", \"doc\": " + jsonStr(d) + ", \"readonly\": " + (readonly ? "true" : "false") + "}");
		return *this;
	}
	// after method() or staticFn(): what it takes and returns, form by form (see Form)
	Class &forms(const std::vector<Form> &fs) {
		lastIn->pop_back();
		for (const Form &f : fs) lastIn->push_back(declJson(Decl{last.name, f.ret, last.doc, f.params}, module + "." + klass->name, lastIn == &jsonStatics));
		return *this;
	}
	Class &method(const std::string &n, std::vector<Param> params, const std::string &ret, const std::string &d, Impl impl) {
		Decl decl{n, ret, d, params};
		last = decl, lastIn = &jsonMethods;
		jsonMethods.push_back(declJson(decl, module + "." + klass->name));
		klass->methods[n] = ClassObject::MethodInfo{Value::Native(guarded(module + "." + klass->name + "." + n, decl, impl, this, true)), AccessLevel::PUBLIC};
		return *this;
	}
	// an object made by the library itself (the result of a function), owning resource p
	Value make(void *p) {
		auto inst = std::make_shared<InstanceObject>(klass.get());
		if (p)
			give(inst.get(), p);
		Value v;
		v.type = ValueType::INSTANCE;
		v.ref = inst;
		return v;
	}
	void *handleOf(const Value &v, int l, int c) {
		auto it = store->handles.find(ticketOf(static_cast<InstanceObject *>(v.ref.get())));
		if (it == store->handles.end())
			throw ValueError(klass->name + " is closed", l, c);
		return it->second;
	}
};

template <class T> T *Args::handle() const { return static_cast<T *>(cls->handleOf(all[0], line, col)); }
template <class T> T *Args::handle(size_t n, Class &c) const { return static_cast<T *>(c.handleOf(v(n), line, col)); }

class Module {
	std::shared_ptr<Env> env;
	std::vector<std::string> symbols;
	std::shared_ptr<ClassObject> ns;
	std::string doc;
	std::vector<std::string> jsonFns, jsonValues;
	Decl last; // the function declared last, for forms()
	std::vector<Class *> classList;
	std::string libVersion = YMMLIB_DEFAULT_VERSION;
	std::vector<std::pair<std::string, std::string>> libDeps; // name, version requirement

	void bind(const std::string &name, const Value &v) {
		ns->staticFields[name] = v;
		for (const auto &s : symbols)
			if (s == "*" || s == name) {
				env->set(name, v, true, true);
				break;
			}
	}

  public:
	Module(std::shared_ptr<Env> e, const std::vector<std::string> &sym, const std::string &name, const std::string &d)
		 : env(std::move(e)), symbols(sym), ns(std::make_shared<ClassObject>(name)), doc(d) {
		ns->mro.push_back(ns.get());
	}
	// manifest data of ylib.json (YMM_LIB_DESCRIBE): the library's version (default: -DYLIB_VERSION="x.y.z" at build time,
	// else 0.0.0) and the libraries it needs (name, version requirement such as ">=0.1.0")
	Module &version(const std::string &v) { libVersion = v; return *this; }
	Module &depends(const std::string &name, const std::string &req = "*") { libDeps.push_back({name, req}); return *this; }
	// for libraries that take function arguments: call(fn, {args}, line, col)
	Caller caller() const { return Caller(env); }
	// after fn(): what it takes and returns, form by form (see Form)
	Module &forms(const std::vector<Form> &fs) {
		jsonFns.pop_back();
		for (const Form &f : fs) jsonFns.push_back(declJson(Decl{last.name, f.ret, last.doc, f.params}, ns->name));
		return *this;
	}
	Module &fn(const std::string &n, std::vector<Param> params, const std::string &ret, const std::string &d, Impl impl) {
		Decl decl{n, ret, d, params};
		last = decl;
		jsonFns.push_back(declJson(decl, ns->name));
		bind(n, Value::Native(guarded(ns->name + "." + n, decl, impl, nullptr, false)));
		return *this;
	}
	Module &value(const std::string &n, const Value &v, const std::string &type, const std::string &d) {
		jsonValues.push_back("{\"name\": " + jsonStr(n) + ", \"type\": " + jsonStr(type) + ", \"doc\": " + jsonStr(d) + "}");
		bind(n, v);
		return *this;
	}
	// a y-- enum (a class that inherits Enum): members in order, each with its value
	Module &enumeration(const std::string &n, const std::string &d, const std::vector<std::pair<std::string, long long>> &members) {
		auto e = std::make_shared<ClassObject>(n); // the constructor puts the class first in its own mro
		Value base = env->exists("Enum") ? env->get("Enum") : Value::None();
		if (base.type == ValueType::CLASS) {
			for (auto *k : static_cast<ClassObject *>(base.ref.get())->mro)
				e->mro.push_back(k);
			e->parents.push_back(base);
		}
		std::string mj;
		for (const auto &m : members) {
			if (e->staticFields.count(m.first))
				continue;
			e->staticFields[m.first] = Value::Int(m.second);
			e->staticOrder.push_back(m.first);
			mj += std::string(mj.empty() ? "" : ", ") + "[" + jsonStr(m.first) + ", " + std::to_string(m.second) + "]";
		}
		g_classEpoch++;
		enumTypes()[n] = e.get();
		enums.push_back(e);
		jsonEnums.push_back("{\"name\": " + jsonStr(n) + ", \"doc\": " + jsonStr(d) + ", \"members\": [" + mj + "]}");
		Value v;
		v.type = ValueType::CLASS;
		v.ref = e;
		bind(n, v);
		return *this;
	}
	std::vector<std::shared_ptr<ClassObject>> enums;
	std::vector<std::string> jsonEnums;
	Class &cls(const std::string &n, const std::string &d) {
		// leaked on purpose: the VM may call a destructor after the library's static objects are gone
		classList.push_back(new Class(ns->name, n, d));
		return *classList.back();
	}
	// call last: binds the classes and the module name, writes the description when asked
	void finish() {
		std::string cj;
		for (Class *c : classList) {
			Value v;
			v.type = ValueType::CLASS;
			v.ref = c->klass;
			bind(c->name(), v);
			std::string mj;
			for (size_t i = 0; i < c->jsonMethods.size(); i++)
				mj += (i ? ",\n      " : "") + c->jsonMethods[i];
			std::string sj, kj, pj;
			for (size_t i = 0; i < c->jsonProperties.size(); i++)
				pj += (i ? ", " : "") + c->jsonProperties[i];
			for (size_t i = 0; i < c->jsonStatics.size(); i++)
				sj += (i ? ",\n      " : "") + c->jsonStatics[i];
			for (size_t i = 0; i < c->jsonConstants.size(); i++)
				kj += (i ? ",\n      " : "") + c->jsonConstants[i];
			cj += std::string(cj.empty() ? "" : ",\n    ") + "{\"name\": " + jsonStr(c->name()) + ", \"doc\": " + jsonStr(c->doc) + ", \"parent\": " + (c->parentName.empty() ? std::string("null") : jsonStr(c->parentName)) + ", \"resource\": " + (c->store->release ? "true" : "false") + ", \"constructor\": " + c->ctorJson + ", \"methods\": [\n      " + mj + "], \"statics\": [\n      " + sj + "], \"constants\": [\n      " + kj + "], \"properties\": [" + pj + "]}";
		}
		Value m;
		m.type = ValueType::CLASS;
		m.ref = ns;
		env->set(ns->name, m, false, false);
		if (const char *dir = getenv("YMM_LIB_DESCRIBE")) {
			auto join = [](const std::vector<std::string> &v) {
				std::string o;
				for (size_t i = 0; i < v.size(); i++)
					o += (i ? ",\n    " : "") + v[i];
				return o;
			};
			std::string body = "\"module\": " + jsonStr(ns->name) + ", \"doc\": " + jsonStr(doc) + ",\n  \"functions\": [\n    " + join(jsonFns) + "],\n  \"values\": [\n    " + join(jsonValues) +
				"],\n  \"enums\": [\n    " + join(jsonEnums) + "],\n  \"classes\": [\n    " + cj + "]}\n";
			auto write = [&](const std::string &path, const std::string &text) {
				if (FILE *f = fopen(path.c_str(), "w")) {
					fputs(text.c_str(), f);
					fclose(f);
				}
			};
			write(std::string(dir) + "/" + ns->name + ".json", "{" + body);
			// the manifest: ONE ylib.json per library (yenv reads it); the description is the same data as <Module>.json
			std::string lower = ns->name, deps;
			for (char &ch : lower)
				ch = (char)tolower((unsigned char)ch);
			for (size_t i = 0; i < libDeps.size(); i++)
				deps += std::string(i ? ", " : "") + jsonStr(libDeps[i].first) + ": " + jsonStr(libDeps[i].second);
#if defined(_WIN32)
			std::string entry = "y-" + lower + ".dll";
#elif defined(__APPLE__)
			std::string entry = "liby-" + lower + ".dylib";
#else
			std::string entry = "liby-" + lower + ".so";
#endif
			write(std::string(dir) + "/ylib.json", "{\"name\": " + jsonStr(ns->name) + ", \"version\": " + jsonStr(libVersion) + ", \"kind\": \"cpp\", \"entry\": " + jsonStr(entry) + ", \"abi\": " + std::to_string(YLANG_ABI_VERSION) +
				", \"dependencies\": {" + deps + "},\n  " + body);
		}
	}
};

} // namespace ymmlib
