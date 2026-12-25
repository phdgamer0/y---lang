#include "ylang/vm.hpp"
#include "objects.hpp"
#include "types.hpp"
#include "ylang/stdlib_args.hpp"
#include "ylang/lib_typed.hpp"
#include <cmath>
#include <ctime>
#include <iomanip>
#include <sstream>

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
		// Stdlib 2: Time.Parse(text, format) -> seconds since the epoch, the text read as UTC with the strftime codes of Time.Format (%Y %m %d %H %M %S %y %b %B %j %p %%)
		define("Parse", [](const vector<Value> &args, int l, int c) {
			std::tm tm{};
			tm.tm_mday = 1;
			tm.tm_year = 70;
			std::istringstream in(args[0].asString());
			in >> std::get_time(&tm, args[1].asString().c_str());
			if (in.fail())
				throw ValueError("Time.Parse: '" + args[0].asString() + "' does not match the format '" + args[1].asString() + "'", l, c);
#ifdef _WIN32
			time_t t = _mkgmtime(&tm);
#else
			time_t t = timegm(&tm);
#endif
			return Value::Float((double)t);
		}, "text:s, format:s");
		define("Local", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 1)
				throw ArgumentError("Local(timestamp)", l, c);
			time_t rawTime = (time_t)std::floor(args[0].asFloat());
			struct tm *t = std::localtime(&rawTime);
			if (!t)
				throw ValueError("Local() timestamp is out of range", l, c);
			ValueMap parts;
			parts[Value::String("year")] = Value::Int(t->tm_year + 1900);
			parts[Value::String("month")] = Value::Int(t->tm_mon + 1);
			parts[Value::String("weekday")] = Value::Int(t->tm_wday);
			parts[Value::String("day")] = Value::Int(t->tm_mday);
			parts[Value::String("hour")] = Value::Int(t->tm_hour);
			parts[Value::String("min")] = Value::Int(t->tm_min);
			parts[Value::String("sec")] = Value::Int(t->tm_sec);
			return Value::Dict(parts);
		}, "timestamp:n");
		// D188: seconds east of UTC that the machine's local time has at `timestamp` (DST included; the TZ variable is read at each call)
		define("UtcOffset", [](const vector<Value> &args, int l, int c) {
			time_t raw = (time_t)std::floor(args[0].asFloat());
			struct tm *t = std::localtime(&raw);
			if (!t)
				throw ValueError("UtcOffset() timestamp is out of range", l, c);
			std::tm lt = *t;
			lt.tm_isdst = 0;
#ifdef _WIN32
			time_t asUtc = _mkgmtime(&lt);
#else
			time_t asUtc = timegm(&lt);
#endif
			return Value::Int((long long)(asUtc - raw));
		}, "timestamp:n");
		Value modVal;
		modVal.type = ValueType::CLASS;
		modVal.ref = moduleNamespace;
		if (symbols.empty())
			env->set("Time", modVal, true, true);
	};
}
