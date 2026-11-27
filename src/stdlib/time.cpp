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
			double ms = args[0].asFloat();
			if (ms < 0)
				throw ValueError("Sleep() cannot wait a negative time", l, c);
			std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(ms));
			return Value::None();
		}, "milliseconds:n");
		define("Now", [](const vector<Value> &args, int l, int c) {
			auto now = std::chrono::system_clock::now();
			auto duration = now.time_since_epoch();
			double seconds = std::chrono::duration<double>(duration).count();
			return Value::Float(seconds);
		}, "");
		define("Clock", [](const vector<Value> &args, int l, int c) {
			auto now = std::chrono::high_resolution_clock::now();
			double ms =
				std::chrono::duration<double, std::milli>(now.time_since_epoch())
					.count();
			return Value::Float(ms);
		}, "");
		define("Format", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 2)
				throw ArgumentError("Format(timestamp, formatStr)", l, c);
			time_t rawTime = (time_t)args[0].asFloat();
			string fmt = valueToString(args[1]);
			struct tm *timeInfo = std::localtime(&rawTime);
			if (!timeInfo)
				throw ValueError("Format() timestamp is out of range", l, c);
			string buffer(fmt.size() * 8 + 64, '\0');
			size_t n = std::strftime(&buffer[0], buffer.size(), fmt.c_str(), timeInfo);
			buffer.resize(n);
			return Value::String(buffer);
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
