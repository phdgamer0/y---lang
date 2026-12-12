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

void Interpreter::registerTimeModule() {
	modules["Time"] = [](std::shared_ptr<Env> env, const vector<string> &symbols) {
		auto moduleNamespace = std::make_shared<ClassObject>("Time");
		moduleNamespace->mro.push_back(moduleNamespace.get());
		auto define = [&](string name, NativeFunc f, const char *spec = nullptr) {
			if (spec)
				f = guardNative("Time." + name, spec, f);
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
		define("Sleep", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 1)
				throw ArgumentError("Sleep(milliseconds)", l, c);
			ylt::TimeSleep(args[0].asFloat(), l, c);
			return Value::None();
		}, "milliseconds:n");
		define("Now", [](const vector<Value> &args, int l, int c) {
			return Value::Float(ylt::TimeNow());
		}, "");
		define("Clock", [](const vector<Value> &args, int l, int c) {
			return Value::Float(ylt::TimeClock());
		}, "");
		define("Format", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 2)
				throw ArgumentError("Format(timestamp, formatStr)", l, c);
			return Value::String(ylt::TimeFormat(args[0].asFloat(), valueToString(args[1]), l, c));
		}, "timestamp:n, format:s");
		define("Local", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 1)
				throw ArgumentError("Local(timestamp)", l, c);
			time_t rawTime = (time_t)args[0].asFloat();
			struct tm *t = std::localtime(&rawTime);
			if (!t)
				throw ValueError("Local() timestamp is out of range", l, c);
			unordered_map<Value, Value, ValueHash, ValueEqual> parts;
			parts[Value::String("year")] = Value::Int(t->tm_year + 1900);
			parts[Value::String("month")] = Value::Int(t->tm_mon + 1);
			parts[Value::String("weekday")] = Value::Int(t->tm_wday);
			parts[Value::String("day")] = Value::Int(t->tm_mday);
			parts[Value::String("hour")] = Value::Int(t->tm_hour);
			parts[Value::String("min")] = Value::Int(t->tm_min);
			parts[Value::String("sec")] = Value::Int(t->tm_sec);
			return Value::Dict(parts);
		}, "timestamp:n");
		Value modVal;
		modVal.type = ValueType::CLASS;
		modVal.ref = moduleNamespace;
		if (symbols.empty())
			env->set("Time", modVal, true, true);
	};
}
