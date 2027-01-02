// test library for ymmlib.hpp: plain functions, a value, a resource class, an object made by a function
#include "ymmlib.hpp"
#ifndef _WIN32
#include <conc.hpp>
#include <unistd.h>
#endif
using namespace ymmlib;
static int live = 0;
struct Buf {
	std::vector<double> data;
};
extern "C" void YlangLoadModule(std::shared_ptr<Env> env, const std::vector<std::string> &symbols) {
	Module m(env, symbols, "KitTest", "Test library of the y-- library kit.");
	m.fn("Add", {{"a", "int"}, {"b", "int"}}, "int", "Sum of two ints.", [](Args &a) { return Value::Int(a.i(0) + a.i(1)); });
	m.fn("Scale", {{"x", "float"}, {"k?", "float"}}, "float", "x times k (k defaults to 2).", [](Args &a) { return Value::Float(a.f(0) * (a.has(1) ? a.f(1) : 2.0)); });
	m.fn("Total", {{"xs", "list[num]"}}, "float", "Sum of a list of numbers.", [](Args &a) {
		double s = 0;
		for (const auto &e : static_cast<ListObject *>(a.v(0).ref.get())->elements)
			s += e.type == ValueType::INT ? (double)e.asInt() : e.asFloat();
		return Value::Float(s);
	});
	m.fn("Show", {{"x", "int | str"}}, "str", "Text of an int or a string.", [](Args &a) { return Value::String(a.v(0).type == ValueType::INT ? std::to_string(a.i(0)) : a.s(0)); });
	m.fn("Live", {}, "int", "Number of buffers not yet released.", [](Args &) { return Value::Int(live); });
	m.value("ANSWER", Value::Int(42), "int", "A constant.");

	Class &B = m.cls("Buffer", "A block of samples owned by the library.");
	B.resource([](void *p) { delete static_cast<Buf *>(p); --live; });
	B.ctor({{"n", "int"}}, "A buffer of n zero samples.", [](Args &a) -> void * {
		if (a.i(0) < 0) throw ValueError("KitTest.Buffer: n must not be negative", a.line, a.col);
		++live;
		return new Buf{std::vector<double>((size_t)a.i(0), 0.0)};
	});
	B.method("size", {}, "int", "Number of samples.", [](Args &a) { return Value::Int((long long)a.handle<Buf>()->data.size()); });
	B.method("set", {{"i", "int"}, {"x", "float"}}, "None", "Write sample i.", [](Args &a) {
		auto *b = a.handle<Buf>();
		if (a.i(0) < 0 || (size_t)a.i(0) >= b->data.size()) throw IndexError("KitTest.Buffer.set: index " + std::to_string(a.i(0)) + " out of range", a.line, a.col);
		b->data[(size_t)a.i(0)] = a.f(1);
		return Value::None();
	});
	B.method("get", {{"i", "int"}}, "float", "Read sample i.", [](Args &a) {
		auto *b = a.handle<Buf>();
		if (a.i(0) < 0 || (size_t)a.i(0) >= b->data.size()) throw IndexError("KitTest.Buffer.get: index " + std::to_string(a.i(0)) + " out of range", a.line, a.col);
		return Value::Float(b->data[(size_t)a.i(0)]);
	});
	Class *bp = &B;
	B.method("mix", {{"other", "Buffer"}}, "float", "Sum of the first samples of both buffers.", [bp](Args &a) {
		return Value::Float(a.handle<Buf>()->data.at(0) + a.handle<Buf>(0, *bp)->data.at(0));
	});
	m.fn("Ramp", {{"n", "int"}}, "Buffer", "A new buffer holding 0, 1, 2, ...", [bp](Args &a) {
		auto *b = new Buf;
		for (long long i = 0; i < a.i(0); i++) b->data.push_back((double)i);
		++live;
		return bp->make(b);
	});
	// (added to the kit's own test library: a release that waits, lists of library objects, both ways)
	Class &L = m.cls("Link", "A connection that waits a little when it is closed.");
	L.resource([](void *p) {
		int *fd = static_cast<int *>(p);
#ifndef _WIN32
		concWaitFdFor(fd[0], false, 0.01, 0, 0);
		::close(fd[0]);
		::close(fd[1]);
#endif
		delete[] fd;
		--live;
	});
	L.ctor({}, "Opens one.", [](Args &) -> void * {
		int *fd = new int[2]();
#ifndef _WIN32
		if (pipe(fd)) throw RuntimeError("KitTest.Link: no pipe", 0, 0);
#endif
		++live;
		return fd;
	});
	L.method("answer", {}, "int", "Always 42.", [](Args &) { return Value::Int(42); });
	m.fn("Ramps", {{"n", "int"}}, "list[Buffer]", "Buffers of 1, 2, ... n samples.", [bp](Args &a) {
		std::vector<Value> out;
		for (long long i = 1; i <= a.i(0); i++) {
			auto *b = new Buf;
			for (long long j = 0; j < i; j++) b->data.push_back((double)j);
			++live;
			out.push_back(bp->make(b));
		}
		return Value::List(out);
	});
	m.fn("TotalSize", {{"bs", "list[Buffer]"}}, "int", "Total number of samples.", [bp](Args &a) {
		long long n = 0;
		for (const auto &e : static_cast<ListObject *>(a.v(0).ref.get())->elements) n += (long long)bp->handleOf(e, a.line, a.col) ? static_cast<Buf *>(bp->handleOf(e, a.line, a.col))->data.size() : 0;
		return Value::Int(n);
	});
	m.fn("JsonEcho", {{"v", "json"}}, "json", "v as it is (a parameter typed json is checked deeply).", [](Args &a) { return a.v(0); });
	Caller call = m.caller();
	m.fn("JsonHeld", {}, "int", "How many functions the Json module has; the library looks the module up once and keeps it.", [call](Args &) {
		static Value ns = call.module("Json");
		return Value::Int((long long)static_cast<ClassObject *>(ns.ref.get())->staticFields.size());
	});
	m.fn("Apply", {{"f", "function"}, {"x", "any"}, {"times?", "int"}}, "any", "f applied to x, times times (default 1).", [call](Args &a) {
		Value v = a.v(1);
		for (long long i = 0, n = a.has(2) ? a.i(2) : 1; i < n; i++)
			v = call(a.v(0), {v}, a.line, a.col);
		return v;
	});
	m.fn("Fold", {{"f", "function"}, {"xs", "list"}, {"start", "any"}}, "any", "f(f(start, xs[0]), xs[1]) ...", [call](Args &a) {
		Value acc = a.v(2);
		for (const auto &e : static_cast<ListObject *>(a.v(1).ref.get())->elements)
			acc = call(a.v(0), {acc, e}, a.line, a.col);
		return acc;
	});
	auto listeners = std::make_shared<std::vector<Value>>(); // held by C++ only, like the handlers of a web server
	m.fn("Listen", {{"f", "function"}}, "None", "Keeps f; Emit calls it.", [listeners](Args &a) { listeners->push_back(a.v(0)); return Value::None(); });
	m.fn("Emit", {{"x", "any"}}, "int", "Calls every kept function with x; how many there were.", [call, listeners](Args &a) {
		for (const Value &f : *listeners) call(f, {a.v(0)}, a.line, a.col);
		return Value::Int((long long)listeners->size());
	});
	// enums, static functions, class constants
	m.enumeration("Shade", "Test enum.", {{"DARK", 0}, {"MID", 5}, {"LIGHT", 6}});
	m.fn("ShadeName", {{"s", "Shade"}}, "str", "The name of a shade.", [](Args &a) { return Value::String(a.i(0) == 0 ? "dark" : a.i(0) == 5 ? "mid" : "light"); });
	Class &P = m.cls("Pt", "A point made by a static function.");
	P.staticFn("origin", {}, "Pt", "The origin.", [&P](Args &) {
		Value v = P.make(nullptr);
		static_cast<InstanceObject *>(v.ref.get())->fields["x"] = Value::Int(0);
		static_cast<InstanceObject *>(v.ref.get())->fields["tag"] = Value::String("origin");
		static_cast<InstanceObject *>(v.ref.get())->fields["n"] = Value::Int(1);
		static_cast<InstanceObject *>(v.ref.get())->fields["w"] = Value::Float(0.5);
		static_cast<InstanceObject *>(v.ref.get())->fields["ok"] = Value::Bool(false);
		return v;
	});
	P.staticFn("at", {{"x", "int"}}, "Pt", "A point at x.", [&P](Args &a) {
		Value v = P.make(nullptr);
		static_cast<InstanceObject *>(v.ref.get())->fields["x"] = Value::Int(a.i(0));
		static_cast<InstanceObject *>(v.ref.get())->fields["tag"] = Value::String("at");
		static_cast<InstanceObject *>(v.ref.get())->fields["n"] = Value::Int(1);
		static_cast<InstanceObject *>(v.ref.get())->fields["w"] = Value::Float(0.5);
		static_cast<InstanceObject *>(v.ref.get())->fields["ok"] = Value::Bool(false);
		return v;
	});
	P.property("x", "int", "The x coordinate.", true).property("tag", "str", "A label.").property("n", "int", "A count.").property("w", "float", "A weight.").property("ok", "bool", "A flag.").property("next", "Pt", "Another point (there once it is set).");
	static const auto bytesOrStr = [](const std::string &s) { return Value::Bytes(std::vector<uint8_t>(s.begin(), s.end())); };
	// fields and arguments of every shape a library describes: a list, a dict, unions with bytes and lists, objects inside them
	static const auto xOf = [](const Value &v) { return v.type == ValueType::INT ? v.asInt() : static_cast<InstanceObject *>(v.ref.get())->fields["x"].asInt(); };
	static const auto pt = [&P](long long x) { Value v = P.make(nullptr); static_cast<InstanceObject *>(v.ref.get())->fields["x"] = Value::Int(x); return v; };
	P.method("__plus__", {{"other", "Pt | int"}}, "Pt", "The sum of two points, or of a point and a number.", [](Args &a) { return pt(xOf(a.all[0]) + xOf(a.v(0))); });
	P.method("__minus__", {{"other", "Pt | int"}}, "Pt", "The difference.", [](Args &a) { return pt(xOf(a.all[0]) - xOf(a.v(0))); });
	P.method("__negative__", {}, "Pt", "The point on the other side.", [](Args &a) { return pt(-xOf(a.all[0])); });
	Class &X = m.cls("Box", "An object with fields of many types.");
	X.ctor({{"name", "str"}}, "A box.", [&P](Args &a) -> void * {
		auto point = [&](long long x) { Value v = P.make(nullptr); static_cast<InstanceObject *>(v.ref.get())->fields["x"] = Value::Int(x); return v; };
		auto &f = a.self()->fields;
		f["tags"] = Value::List({a.v(0), Value::String("box")});
		f["meta"] = Value::Dict(ValueMap{{Value::String("name"), a.v(0)}, {Value::String("kind"), Value::String("test")}});
		f["near"] = Value::None();
		f["value"] = Value::String("text");
		f["grid"] = Value::List({Value::List({Value::Int(1), Value::Int(2)}), Value::List({Value::Int(3)})});
		f["points"] = Value::Dict(ValueMap{{Value::String("a"), point(1)}, {Value::String("b"), point(2)}});
		f["weights"] = Value::List({Value::Float(0.5)});
		f["origin"] = Value::Vector({Value::Float(1.5), Value::Float(2)});
		f["limit"] = Value::None();
		return nullptr;
	});
	X.property("tags", "list[str]", "Words.").property("meta", "dict[str, str]", "Notes.").property("near", "Pt | None", "A point, or None.").property("value", "str | bytes | list[int]", "Anything.");
	X.property("grid", "list[list[int]]", "Rows.", true).property("points", "dict[str, Pt]", "Points by name.", true).property("weights", "list[float]", "Numbers.").property("origin", "vector[float]", "Two numbers.").property("limit", "num | None", "A number, or None.");
	X.method("measure", {{"scale", "float"}, {"@w", "int"}, {"@label?", "str"}, {"@at?", "Pt"}}, "bool", "Writes a width, a label and a point; the answer is whether the scale is above 0.", [&P](Args &a) {
		*a.v(1).get_ptr_safe() = Value::Int((long long)(a.f(0) * 10));
		if (a.has(2)) *a.v(2).get_ptr_safe() = Value::String(a.s(2) + "+");
		if (a.has(3)) { Value v = P.make(nullptr); static_cast<InstanceObject *>(v.ref.get())->fields["x"] = Value::Int(77); *a.v(3).get_ptr_safe() = v; }
		return Value::Bool(a.f(0) > 0);
	});
	X.method("text", {}, "str", "Every field as text.", [](Args &a) {
		std::string s;
		for (const char *n : {"tags", "meta", "value", "grid", "weights"}) s += (s.empty() ? "" : " ") + valueToString(a.self()->fields[n]);
		return Value::String(s);
	});
	m.fn("Describe", {{"parts", "dict[str, str | int | float | bool]"}, {"lists?", "dict[str, list[int]]"}}, "str", "The dict as text.", [](Args &a) { return Value::String(valueToString(a.v(0)) + (a.has(1) ? valueToString(a.v(1)) : "")); });
	m.fn("Mixed", {{"i", "int"}}, "Pt | int | bytes | None", "A result of several kinds.", [&P](Args &a) -> Value {
		if (a.i(0) == 0) return Value::None();
		if (a.i(0) == 1) return Value::Int(7);
		if (a.i(0) == 2) return bytesOrStr("ab");
		Value v = P.make(nullptr);
		static_cast<InstanceObject *>(v.ref.get())->fields["x"] = Value::Int(a.i(0));
		return v;
	});
	m.fn("Send", {{"fn", "function[(str | bytes | int | None) -> Pt | int | None]"}}, "str", "Calls fn with a value of each kind.", [call](Args &a) {
		std::string s;
		for (const Value &v : {Value::String("s"), bytesOrStr("b"), Value::Int(3), Value::None()}) s += valueToString(call(a.v(0), {v}, a.line, a.col)) + ";";
		return Value::String(s);
	});
	m.fn("Text", {{"value", "any"}}, "str", "Any value as print shows it.", [](Args &a) { return Value::String(valueToString(a.v(0))); });
	m.fn("Options", {{"name", "str"}, {"options?", "dict"}, {"%width", "int"}, {"%title", "str"}, {"%scale", "float"}, {"%on_change", "function[(str) -> int]"}, {"%sizes", "list[int]"}}, "str", "The name and each option as key=value; an option that is a function is called with the name.", [call](Args &a) {
		std::string r = a.s(0);
		if (!a.has(1)) return Value::String(r);
		for (auto &kv : static_cast<DictObject *>(a.v(1).ref.get())->items) {
			const Value v = kv.second.type == ValueType::FUNCTION || kv.second.type == ValueType::NATIVE_FUNCTION ? call(kv.second, {a.v(0)}, a.line, a.col) : kv.second;
			r += " " + kv.first.asString() + "=" + valueToString(v);
		}
		return Value::String(r);
	});
	m.fn("Window", {{"title", "str"}, {"width?", "int"}, {"height?", "int"}, {"color?", "Pt | list[num]"}, {"on_close?", "function[() -> None]"}}, "str", "What was given; the ones left out as -.", [](Args &a) {
		std::string r = a.s(0);
		for (size_t i = 1; i < 5; i++) r += a.has(i) ? i == 4 ? " f" : " " + valueToString(a.v(i)) : " -";
		return Value::String(r);
	});
	// results and parameters with full types
	m.fn("Format", {}, "dict[str, int | str | bool]", "A dict with values of several types.", [](Args &) {
		return Value::Dict({{Value::String("rate"), Value::Int(48000)}, {Value::String("name"), Value::String("s16")}, {Value::String("planar"), Value::Bool(false)}});
	});
	m.fn("Rows", {{"n", "int"}}, "list[dict[str, int]]", "n dicts.", [](Args &a) {
		std::vector<Value> r;
		for (long long i = 0; i < a.i(0); i++) r.push_back(Value::Dict({{Value::String("id"), Value::Int(i)}}));
		return Value::List(r);
	});
	m.fn("Columns", {}, "list[dict[str, str | int | list[str]]]", "Two columns of a table: values of three kinds in one dict.", [](Args &) {
		auto col = [](const char *n, long long k, std::vector<Value> c) { return Value::Dict({{Value::String("name"), Value::String(n)}, {Value::String("kind"), Value::Int(k)}, {Value::String("categories"), Value::List(c)}}); };
		return Value::List({col("width", 1, {}), col("color", 3, {Value::String("blue"), Value::String("red")})});
	});
	m.fn("Extent", {{"scale?", "float"}}, "vector[float]", "A width and a height.", [](Args &a) {
		const double k = a.has(0) ? a.f(0) : 1;
		return Value::Vector({Value::Float(640 * k), Value::Float(480 * k)});
	});
	m.fn("Named", {{"n", "int"}}, "tuple[str, int]", "A name and its number.", [](Args &a) { return Value::Tuple({Value::String("n" + std::to_string(a.i(0))), a.v(0)}); });
	m.fn("Length", {{"at", "Pt | vector[num] | list[num]"}}, "float", "x + y of a point, a vector or a list.", [](Args &a) {
		if (a.v(0).type == ValueType::INSTANCE) return Value::Float((double)static_cast<InstanceObject *>(a.v(0).ref.get())->fields["x"].asInt());
		double s = 0;
		for (const auto &e : a.v(0).type == ValueType::LIST ? static_cast<ListObject *>(a.v(0).ref.get())->elements : static_cast<VectorObject *>(a.v(0).ref.get())->elements) s += e.asFloat();
		return Value::Float(s);
	});
	m.fn("Each", {{"n", "int"}, {"fn", "function[(Pt, int) -> bool]"}}, "int", "Calls fn with a point and its index until it answers false; how many calls were made.", [&P, call](Args &a) {
		long long i = 0;
		for (; i < a.i(0); i++) {
			Value v = P.make(nullptr);
			auto &f = static_cast<InstanceObject *>(v.ref.get())->fields;
			f["x"] = Value::Int(i * 10), f["tag"] = Value::String("each"), f["n"] = Value::Int(0), f["w"] = Value::Float(0), f["ok"] = Value::Bool(true);
			if (!call(a.v(1), {v, Value::Int(i)}, a.line, a.col).asBool()) return Value::Int(i + 1);
		}
		return Value::Int(i);
	});
	m.fn("Measure", {{"text", "str"}, {"@w?", "int"}, {"@h?", "float"}, {"@name?", "str"}}, "bool", "Writes the width, height and name of a text; the ones not wanted are left out.", [](Args &a) {
		if (a.has(1)) *a.v(1).get_ptr_safe() = Value::Int((long long)a.s(0).size());
		if (a.has(2)) *a.v(2).get_ptr_safe() = Value::Float(1.5);
		if (a.has(3)) *a.v(3).get_ptr_safe() = Value::String(a.s(0) + "!");
		return Value::Bool(true);
	});
	m.fn("Twice", {{"x", "int | str"}}, "int | str", "x and x: the result is of the kind of x.", [](Args &a) { return a.v(0).type == ValueType::INT ? Value::Int(2 * a.i(0)) : Value::String(a.s(0) + a.s(0)); })
		.forms({{{{"x", "int"}}, "int"}, {{{"x", "str"}}, "str"}});
	m.fn("First", {{"xs", "list[list[list[float]]] | list[list[float]] | list[float]"}}, "list[list[float]] | list[float] | float", "The first element of xs.", [](Args &a) { return static_cast<ListObject *>(a.v(0).ref.get())->elements.at(0); })
		.forms({{{{"xs", "list[list[list[float]]]"}}, "list[list[float]]"}, {{{"xs", "list[list[float]]"}}, "list[float]"}, {{{"xs", "list[float]"}}, "float"}});
	m.fn("Fill", {{"@xs?", "list[float]"}, {"n", "int"}}, "int", "Writes a list of n numbers to xs (an optional parameter in front of a required one).", [](Args &a) {
		std::vector<Value> r;
		for (long long i = 0; i < a.i(1); i++) r.push_back(Value::Float(0.5 + (double)i));
		if (a.has(0)) *a.v(0).get_ptr_safe() = Value::List(r);
		return Value::Int(a.has(0) ? a.i(1) : 0);
	});
	m.fn("Shape", {{"rows", "list[list[Pt | str | int]]"}, {"options?", "dict"}, {"%colors", "list[vector[num] | Pt | int]"}}, "str", "The kinds of the cells, row by row, and the number of colors.", [](Args &a) {
		auto items = [](const Value &v) { return static_cast<ListObject *>(v.ref.get())->elements; };
		std::string s;
		for (const Value &row : items(a.v(0))) {
			for (const Value &c : items(row)) s += c.type == ValueType::INT ? 'i' : c.type == ValueType::STRING ? 's' : 'p';
			s += '/';
		}
		return Value::String(s + std::to_string(a.has(1) ? items(static_cast<DictObject *>(a.v(1).ref.get())->items.begin()->second).size() : 0));
	});
	m.fn("Take", {{"n", "int"}, {"@p", "Pt"}}, "Pt | bool | None", "While n is above 0: p becomes the point at n, and the answer is true.", [&P](Args &a) {
		if (a.i(0) <= 0) return Value::Bool(false);
		Value v = P.make(nullptr);
		auto &f = static_cast<InstanceObject *>(v.ref.get())->fields;
		f["x"] = Value::Int(a.i(0)), f["tag"] = Value::String("taken"), f["n"] = Value::Int(0), f["w"] = Value::Float(1.5), f["ok"] = Value::Bool(true);
		*a.v(1).get_ptr_safe() = v;
		return Value::Bool(true);
	});
	P.constant("LIMIT", Value::Int(99), "int", "A constant.");
	m.enumeration("Opt", "Flags.", {{"A", 1}, {"B", 2}, {"C", 4}});
	m.fn("Combine", {{"base", "int"}, {"*flags", "Opt | list | int"}}, "int", "base ORed with every flag given.", [](Args &a) { return Value::Int(a.i(0) | a.flags(1)); });
	m.fn("Divmod", {{"a", "int"}, {"b", "int"}, {"@rem", "int"}}, "int", "a / b; the remainder is written to rem.", [](Args &a) {
		if (a.i(1) == 0) throw ValueError("KitTest.Divmod: b is zero", a.line, a.col);
		*a.v(2).get_ptr_safe() = Value::Int(a.i(0) % a.i(1));
		return Value::Int(a.i(0) / a.i(1));
	});
	m.fn("Parse", {{"text", "str"}}, "dict | list | str | int | float | bool | None", "A value from a text: ints and floats as numbers, true / false, null, [] an empty list, {} an empty dict, else the text.", [](Args &a) {
		std::string t = a.s(0);
		if (t == "null") return Value::None();
		if (t == "true" || t == "false") return Value::Bool(t == "true");
		if (t == "[]") return Value::List({});
		if (t == "{}") return Value::Dict(ValueMap());
		char *end = nullptr;
		long long n = strtoll(t.c_str(), &end, 10);
		if (!t.empty() && *end == 0) return Value::Int(n);
		double d = strtod(t.c_str(), &end);
		if (!t.empty() && *end == 0) return Value::Float(d);
		return Value::String(t);
	});
	m.fn("Pick", {{"n", "int"}}, "int | str | None", "None for 0, an int for 1, else the text.", [](Args &a) {
		if (a.i(0) == 0) return Value::None();
		return a.i(0) == 1 ? Value::Int(10) : Value::String("text");
	});
	// what a library needs of ymm besides the shared variables: dict and set slots, copies, big integers, ordering (on Windows each one is an entry of the host table)
	m.fn("Squares", {{"n", "int"}}, "dict[tuple[int, str], int]", "A dict from the tuples (i, \"k\") to i * i.", [](Args &a) {
		ValueMap d;
		for (long long i = 1; i <= a.i(0); i++) dictSlot(d, Value::Tuple({Value::Int(i), Value::String("k")})) = Value::Int(i * i);
		return Value::Dict(d);
	});
	m.fn("Distinct", {{"xs", "list[any]"}}, "set[any]", "The elements of xs once each.", [](Args &a) {
		ValueSet s;
		for (const auto &e : static_cast<ListObject *>(a.v(0).ref.get())->elements) setAdd(s, e);
		return Value::Set(s);
	});
	m.fn("BigSum", {{"xs", "list[int | bigint]"}}, "int | bigint", "The sum of the numbers of xs, exact.", [](Args &a) {
		Value sum = Value::Int(0);
		for (const auto &e : static_cast<ListObject *>(a.v(0).ref.get())->elements) sum = BigIntObject::add(sum, e);
		return sum;
	});
	m.fn("BigLess", {{"a", "bigint"}, {"b", "bigint"}}, "bool", "a < b.", [](Args &a) {
		return Value::Bool(*static_cast<BigIntObject *>(a.v(0).ref.get()) < *static_cast<BigIntObject *>(a.v(1).ref.get()));
	});
	m.fn("BigDivMod", {{"a", "bigint"}, {"b", "bigint"}}, "list[bigint]", "[a / b, a % b].", [](Args &a) {
		auto qr = static_cast<BigIntObject *>(a.v(0).ref.get())->divMod(*static_cast<BigIntObject *>(a.v(1).ref.get()));
		return Value::List({Value::BigInt(std::make_shared<BigIntObject>(qr.first)), Value::BigInt(std::make_shared<BigIntObject>(qr.second))});
	});
	m.fn("Sorted", {{"xs", "list[any]"}}, "list[any]", "xs in ascending order (numbers or strings).", [](Args &a) {
		std::vector<Value> v = static_cast<ListObject *>(a.v(0).ref.get())->elements;
		std::stable_sort(v.begin(), v.end(), [](const Value &x, const Value &y) { return lessValue(x, y, builtinEnv, nullptr, nullptr); });
		return Value::List(v);
	});
	m.fn("Cloned", {{"x", "list[Pt]"}}, "list[Pt]", "A deep copy of x.", [](Args &a) { return deepCopy(a.v(0)); });
	m.fn("SharesObjects", {{"xs", "list[Pt]"}}, "bool", "Is a copy made while instances are shared made of the same objects?", [](Args &a) {
		ShareInstancesScope share;
		Value copy = deepCopy(a.v(0));
		auto &o = static_cast<ListObject *>(a.v(0).ref.get())->elements;
		auto &c = static_cast<ListObject *>(copy.ref.get())->elements;
		return Value::Bool(!o.empty() && o[0].ref == c[0].ref);
	});
	m.fn("Names", {}, "list[str]", "Functions of ymm that a library may call: scopes, set look-up, the text of a big integer, errors, the length of a range.", [](Args &a) {
		Env e;
		e.declare("k", Value::Int(1), false, false);
		e.assign("k", Value::Int(2));
		ValueSet s;
		setAdd(s, Value::String("in"));
		Value range = Value::Range(0, 10, 3, true, false, false, false, false), big = Value::BigInt("36893488147419103232");
		LangError err = makeError("ValueError", "text", a.line, a.col);
		auto found = [&](const char *t) { return Value::String(setFind(s, Value::String(t)) == s.end() ? "no" : "yes"); };
		return Value::List({Value::String(valueToString(e.get("k"), 0, 0)), found("in"), found("out"), Value::String(bigIntToString(static_cast<BigIntObject *>(big.ref.get()))),
			Value::String(err.type + " " + err.message + (err.code == 0 ? " no code" : "")), Value::String(std::to_string(rangeLength(static_cast<RangeObject *>(range.ref.get()))))});
	});
	m.finish();
}
