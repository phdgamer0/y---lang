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

void Interpreter::registerRegexModule() {

#ifndef _WIN32

#endif

	modules["Regex"] = [this](std::shared_ptr<Env> env, const vector<string> &symbols) {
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

		auto getSubject = [&](const Value &arg, int l, int c) -> string {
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
				return buffer.str();
			}
			throw ArgumentError("Regex subject must be a String or a File", l, c);
		};

		define("match", [=](const vector<Value> &args, int l, int c) {
			if (args.size() != 2)
				throw ArgumentError("Regex.match(pattern, string/file)", l, c);
			string pattern = args[0].asString();
			string subject = getSubject(args[1], l, c);
			return Value::Bool(ylt::RegexMatch(pattern, subject, l, c));
		}, "pattern:s, subject:a");

		define("search", [=](const vector<Value> &args, int l, int c) {
			if (args.size() != 2)
				throw ArgumentError("Regex.search(pattern, string/file)", l, c);
			string pattern = args[0].asString();
			string subject = getSubject(args[1], l, c);
			std::vector<Value> results;
			for (auto &m : ylt::RegexSearch(pattern, subject, l, c)) results.push_back(Value::String(m));
			return Value::List(results);
		}, "pattern:s, subject:a");

		define("find_all", [=](const vector<Value> &args, int l, int c) {
			if (args.size() != 2)
				throw ArgumentError("Regex.find_all(pattern, string/file)", l, c);
			string pattern = args[0].asString();
			string subject = getSubject(args[1], l, c);
			std::vector<Value> results;
			for (auto &m : ylt::RegexFindAll(pattern, subject, l, c)) results.push_back(Value::String(m));
			return Value::List(results);
		}, "pattern:s, subject:a");

		define("replace", [=](const vector<Value> &args, int l, int c) {
			if (args.size() != 3)
				throw ArgumentError("Regex.replace(pattern, string/file, replacement)", l, c);
			string pattern = args[0].asString();
			string subject = getSubject(args[1], l, c);
			string repl = args[2].asString();
			return Value::String(ylt::RegexReplace(pattern, subject, repl, l, c));
		}, "pattern:s, subject:a, replacement:s");

		Value modVal;
		modVal.type = ValueType::CLASS;
		modVal.ref = moduleNamespace;
		if (symbols.empty())
			env->set("Regex", modVal, true, true);
	};
}
