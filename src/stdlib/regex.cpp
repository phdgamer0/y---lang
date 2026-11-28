#include "ylang/vm.hpp"
#include "objects.hpp"
#include "types.hpp"
#include "ylang/stdlib_args.hpp"

#ifdef _WIN32
#include <shellapi.h>
#include <windows.h>
#else
#include <dlfcn.h>
#endif

// libstdc++ sometimes reports the wrong reason (a leading '*' says "Mismatched '(' and ')'"): trust only what the pattern shows
static string regexMessage(const string &pattern, const std::regex_error &e) {
	if (e.code() == std::regex_constants::error_paren && pattern.find_first_of("()") == string::npos)
		return "Regex error: invalid pattern '" + pattern + "' (for example nothing before a repeat like '*')";
	for (size_t i = pattern.find("(?"); i != string::npos; i = pattern.find("(?", i + 1))
		if (i + 2 < pattern.size() && string(":=!<").find(pattern[i + 2]) == string::npos)
			return "Regex error: unsupported syntax '(?" + string(1, pattern[i + 2]) + "...' in '" + pattern + "' (inline flags such as (?i) are not supported; only (?: (?= (?! groups are)";
	return string("Regex error: ") + e.what();
}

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
				fileObj->stream.clear();
				fileObj->stream.seekg(0, std::ios::beg);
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
			try {
				std::regex re(pattern);
				return Value::Bool(std::regex_match(subject, re));
			} catch (const std::regex_error &e) {
				throw RuntimeError(regexMessage(pattern, e), l, c);
			}
		}, "pattern:s, subject:a");

		define("search", [=](const vector<Value> &args, int l, int c) {
			if (args.size() != 2)
				throw ArgumentError("Regex.search(pattern, string/file)", l, c);
			string pattern = args[0].asString();
			string subject = getSubject(args[1], l, c);
			try {
				std::regex re(pattern);
				std::smatch m;
				if (std::regex_search(subject, m, re)) {
					std::vector<Value> results;
					for (auto &match : m) {
						results.push_back(Value::String(match.str()));
					}
					return Value::List(results);
				}
				return Value::List({});
			} catch (const std::regex_error &e) {
				throw RuntimeError(regexMessage(pattern, e), l, c);
			}
		}, "pattern:s, subject:a");

		define("find_all", [=](const vector<Value> &args, int l, int c) {
			if (args.size() != 2)
				throw ArgumentError("Regex.find_all(pattern, string/file)", l, c);
			string pattern = args[0].asString();
			string subject = getSubject(args[1], l, c);
			try {
				std::regex re(pattern);
				std::sregex_iterator next(subject.begin(), subject.end(), re);
				std::sregex_iterator end;
				std::vector<Value> results;
				while (next != end) {
					std::smatch match = *next;
					results.push_back(Value::String(match.str()));
					next++;
				}
				return Value::List(results);
			} catch (const std::regex_error &e) {
				throw RuntimeError(regexMessage(pattern, e), l, c);
			}
		}, "pattern:s, subject:a");

		define("replace", [=](const vector<Value> &args, int l, int c) {
			if (args.size() != 3)
				throw ArgumentError("Regex.replace(pattern, string/file, replacement)", l, c);
			string pattern = args[0].asString();
			string subject = getSubject(args[1], l, c);
			string repl = args[2].asString();
			try {
				std::regex re(pattern);
				string result = std::regex_replace(subject, re, repl);
				return Value::String(result);
			} catch (const std::regex_error &e) {
				throw RuntimeError(regexMessage(pattern, e), l, c);
			}
		}, "pattern:s, subject:a, replacement:s");

		Value modVal;
		modVal.type = ValueType::CLASS;
		modVal.ref = moduleNamespace;
		if (symbols.empty())
			env->set("Regex", modVal, true, true);
	};
}
