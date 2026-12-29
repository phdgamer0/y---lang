#include "ylang/vm.hpp"
#include "objects.hpp"
#include "types.hpp"
#include "ylang/stdlib_args.hpp"
#include "ylang/lib_typed.hpp"

#ifdef _WIN32
#include <shellapi.h>
#include <windows.h>
#else
#include <dlfcn.h>
#endif

Value callFunctionFromNative(const Value &fn, const std::vector<Value> &args, int l, int c); // conc.cpp

void Interpreter::registerRegexModule() {

#ifndef _WIN32

#endif

	modules["Regex"] = [](std::shared_ptr<Env> env, const vector<string> &symbols) {
		auto moduleNamespace = std::make_shared<ClassObject>("Regex");
		moduleNamespace->mro.push_back(moduleNamespace.get());

		auto define = [&](string name, NativeFunc f, const char *spec = nullptr) {
			if (spec)
				f = guardNative("Regex." + name, spec, f);
			moduleNamespace->staticFields[name] = Value::Native(f);
			if (symbols.size() == 1 && symbols[0] == "*") {
				env->set(name, Value::Native(f), true);
				return;
			}
			for (const auto &s : symbols)
				if (s == name) {
					env->set(name, Value::Native(f), true);
					break;
				}
		};

		// a string is used where it is: a tokenizer calls span() once per token, and a copy of the whole text each time makes it quadratic
		auto getSubject = [](const Value &arg, string &file, int l, int c) -> const string & {
			if (arg.type == ValueType::STRING) {
				return arg.asString();
			} else if (arg.type == ValueType::FILE) {
				auto *fileObj = static_cast<FileObject *>(arg.ref.get());
				if (!fileObj->isOpen)
					throw RuntimeError("File is closed", l, c);
				if (!fileObj->canRead)
					throw PermissionError("file was not opened for reading: " + fileObj->path, l, c).help("open it with Direction.READ or Direction.READ_WRITE");
				// ruling 15 (2026-12-14): from the handle's current position, like read(); the position ends at the end of the file
				fileObj->stream.clear();
				std::stringstream buffer;
				buffer << fileObj->stream.rdbuf();
				return file = buffer.str();
			}
			throw ArgumentError("Regex subject must be a String or a File", l, c);
		};

		define("match", [=](const vector<Value> &args, int l, int c) {
			if (args.size() != 2)
				throw ArgumentError("Regex.match(pattern, string/file)", l, c);
			const string &pattern = args[0].asString();
			string file;
			const string &subject = getSubject(args[1], file, l, c);
			return Value::Bool(ylt::RegexMatch(pattern, subject, l, c));
		}, "pattern:s, subject:a");

		define("search", [=](const vector<Value> &args, int l, int c) {
			if (args.size() != 2)
				throw ArgumentError("Regex.search(pattern, string/file)", l, c);
			const string &pattern = args[0].asString();
			string file;
			const string &subject = getSubject(args[1], file, l, c);
			std::vector<Value> results;
			for (auto &m : ylt::RegexSearch(pattern, subject, l, c)) results.push_back(Value::String(m));
			return Value::List(results);
		}, "pattern:s, subject:a");

		define("find_all", [=](const vector<Value> &args, int l, int c) {
			if (args.size() != 2)
				throw ArgumentError("Regex.find_all(pattern, string/file)", l, c);
			const string &pattern = args[0].asString();
			string file;
			const string &subject = getSubject(args[1], file, l, c);
			std::vector<Value> results;
			for (auto &m : ylt::RegexFindAll(pattern, subject, l, c)) results.push_back(Value::String(m));
			return Value::List(results);
		}, "pattern:s, subject:a");

		define("replace", [=](const vector<Value> &args, int l, int c) {
			if (args.size() != 3)
				throw ArgumentError("Regex.replace(pattern, string/file, replacement)", l, c);
			const string &pattern = args[0].asString();
			string file;
			const string &subject = getSubject(args[1], file, l, c);
			string repl = args[2].asString();
			return Value::String(ylt::RegexReplace(pattern, subject, repl, l, c));
		}, "pattern:s, subject:a, replacement:s");

		auto strList = [](const std::vector<std::string> &v) {
			std::vector<Value> r;
			r.reserve(v.size());
			for (auto &m : v) r.push_back(Value::String(m));
			return Value::List(r);
		};
		auto intList = [](const std::vector<long long> &v) {
			std::vector<Value> r;
			r.reserve(v.size());
			for (auto m : v) r.push_back(Value::Int(m));
			return Value::List(r);
		};

		// ---- Stdlib 2: spans, named groups, iteration, split, replace with a function, escape, count
		define("span", [=](const vector<Value> &args, int l, int c) {
			string file;
			if (args.size() < 2 || args.size() > 3)
				throw ArgumentError("Regex.span(pattern, string/file, start = 0)", l, c);
			return intList(ylt::RegexSpan(args[0].asString(), getSubject(args[1], file, l, c), args.size() == 3 ? args[2].asInt() : 0, l, c));
		}, "pattern:s, subject:a, ?start:i");
		define("spans", [=](const vector<Value> &args, int l, int c) {
			string file;
			std::vector<Value> r;
			for (auto &sp : ylt::RegexSpans(args[0].asString(), getSubject(args[1], file, l, c), l, c)) r.push_back(intList(sp));
			return Value::List(r);
		}, "pattern:s, subject:a");
		define("find_iter", [=](const vector<Value> &args, int l, int c) {
			string file;
			std::vector<Value> r;
			for (auto &g : ylt::RegexFindIter(args[0].asString(), getSubject(args[1], file, l, c), l, c)) r.push_back(strList(g));
			return Value::List(r);
		}, "pattern:s, subject:a");
		define("named", [=](const vector<Value> &args, int l, int c) {
			string file;
			auto kv = ylt::RegexNamed(args[0].asString(), getSubject(args[1], file, l, c), l, c);
			ValueMap m;
			for (size_t i = 0; i + 1 < kv.size(); i += 2) m[Value::String(kv[i])] = Value::String(kv[i + 1]);
			return Value::Dict(m);
		}, "pattern:s, subject:a");
		define("count", [=](const vector<Value> &args, int l, int c) {
			string file;
			return Value::Int(ylt::RegexCount(args[0].asString(), getSubject(args[1], file, l, c), l, c));
		}, "pattern:s, subject:a");
		define("split", [=](const vector<Value> &args, int l, int c) {
			string file;
			return strList(ylt::RegexSplit(args[0].asString(), getSubject(args[1], file, l, c), args.size() == 3 ? args[2].asInt() : 0, l, c));
		}, "pattern:s, subject:a, ?max_splits:i");
		define("escape", [=](const vector<Value> &args, int /*l*/, int /*c*/) { return Value::String(ylt::RegexEscape(args[0].asString())); }, "text:s");
		define("replace_with", [=](const vector<Value> &args, int l, int c) {
			Value fn = args[2];
			string file;
			const string subject = getSubject(args[1], file, l, c); // a copy: the function may change the text
			string out = ylt::RegexReplaceWith(args[0].asString(), subject, [&](const std::vector<std::string> &gs) {
				std::vector<Value> g;
				g.reserve(gs.size());
				for (auto &x : gs) g.push_back(Value::String(x));
				Value r = callFunctionFromNative(fn, {Value::List(g)}, l, c);
				if (r.type != ValueType::STRING)
					throw TypeError("Regex.replace_with: the function must return a string", l, c);
				return r.asString();
			}, l, c);
			return Value::String(out);
		}, "pattern:s, subject:a, fn:a");

		Value modVal;
		modVal.type = ValueType::CLASS;
		modVal.ref = moduleNamespace;
		if (symbols.empty())
			env->set("Regex", modVal, true, true);
	};
}
