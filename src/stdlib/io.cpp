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

#ifndef _WIN32
#include <sys/wait.h>
#endif
#include <cerrno>
#include <cstring>

namespace {
// std::system returns a wait status; programs want the exit status (and 128+N when a signal killed it)
long long exitStatus(int raw) {
#ifndef _WIN32
	if (raw != -1 && WIFEXITED(raw))
		return WEXITSTATUS(raw);
	if (raw != -1 && WIFSIGNALED(raw))
		return 128 + WTERMSIG(raw);
#endif
	return raw;
}
[[noreturn]] void ioFail(int err, const string &what, const string &path, int l, int c) {
	string msg = what + " '" + path + "': " + std::strerror(err);
	if (err == ENOENT || err == ENOTDIR)
		throw FileNotFoundError(msg, l, c);
	if (err == EACCES || err == EPERM || err == EROFS)
		throw PermissionError(msg, l, c);
	throw IOError(msg, l, c);
}
} // namespace

void Interpreter::registerIoModules() {
	modules["FileStream"] = [](std::shared_ptr<Env> env, const vector<string> &symbols) {
		auto moduleNamespace = std::make_shared<ClassObject>("FileStream");
		moduleNamespace->mro.push_back(moduleNamespace.get());
		auto define = [&](string name, NativeFunc f, const char *spec = nullptr) {
			if (spec)
				f = guardNative("FileStream." + name, spec, f);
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
		define("Open", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 1)
				throw ArgumentError("Open() expects exactly 1 argument (path)", l,
					c);
			string path = valueToString(args[0]);
			auto *fObj = new FileObject(path);
			if (!fObj->isOpen) {
				delete fObj;
				throw FileNotFoundError("Cannot find or open file: " + path, l, c);
			}
			Value v;
			v.type = ValueType::FILE;
			v.ref = std::shared_ptr<HeapObject>(fObj);
			return v;
		}, "path:s");
		define("SafeOpen", [](const vector<Value> &args, int l, int c) {
			if (args.size() < 1 || args.size() > 2)
				throw ArgumentError(
					"SafeOpen() expects path and optional failure value", l, c);
			string path = valueToString(args[0]);
			Value failVal = (args.size() == 2) ? args[1] : Value::None();
			auto *fObj = new FileObject(path);
			if (!fObj->isOpen) {
				delete fObj;
				return failVal;
			}
			Value v;
			v.type = ValueType::FILE;
			v.ref = std::shared_ptr<HeapObject>(fObj);
			return v;
		}, "path:s, ?failure:a");
		Value modVal;
		modVal.type = ValueType::CLASS;
		modVal.ref = moduleNamespace;
		if (symbols.empty())
			env->set("FileStream", modVal, true, true);
	};
	modules["Os"] = [](std::shared_ptr<Env> env, const vector<string> &symbols) {
		auto moduleNamespace = std::make_shared<ClassObject>("Os");
		moduleNamespace->mro.push_back(moduleNamespace.get());
		auto define = [&](string name, NativeFunc f, const char *spec = nullptr) {
			if (spec)
				f = guardNative("Os." + name, spec, f);
			// a std::filesystem call that fails must be an error the program can catch, never an uncaught C++ exception
			f = [f](const vector<Value> &args, int l, int c) {
				try {
					return f(args, l, c);
				} catch (const std::filesystem::filesystem_error &e) {
					ioFail(e.code().value(), "cannot access", e.path1().string(), l, c);
				}
			};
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
		define("Make", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 2)
				throw ArgumentError("Make() expects (path, name)", l, c);
			string loc = valueToString(args[0]);
			string name = valueToString(args[1]);
			string fullPath = loc;
			if (!fullPath.empty() && fullPath.back() != '/' && fullPath.back() != '\\')
				fullPath += "/";
			fullPath += name;
			std::ofstream outfile(fullPath);
			if (!outfile)
				ioFail(fs::is_directory(loc) ? EACCES : ENOENT, "cannot create file", fullPath, l, c);
			outfile.close();
			return Value::None();
		}, "path:s, name:s");
		define("Remove", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 1)
				throw ArgumentError("Remove() expects 1 argument (path)", l, c);
			string path = valueToString(args[0]);
			std::error_code isdirEc;
			if (fs::is_directory(path, isdirEc))
				throw IOError("cannot remove '" + path + "': is a directory (use Os.RmDir)", l, c);
			if (std::remove(path.c_str()) != 0)
				ioFail(errno, "cannot remove", path, l, c);
			return Value::None();
		}, "path:s");
		define("Exists", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 2)
				throw ArgumentError("Exists() expects 2 arguments (path, name)", l, c);
			string loc = valueToString(args[0]);
			string name = valueToString(args[1]);
			string fullPath = loc;
			if (!fullPath.empty() && fullPath.back() != '/' && fullPath.back() != '\\')
				fullPath += "/";
			fullPath += name;
			std::ifstream f(fullPath);
			return Value::Bool(f.good());
		}, "path:s, name:s");
		define("ListNames", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 1)
				throw ArgumentError("ListNames() expects 1 argument (path)", l, c);
			string pathStr = valueToString(args[0]);
			fs::path p(pathStr);
			if (!fs::exists(p))
				throw FileNotFoundError("Path not found: " + pathStr, l, c);
			vector<Value> results;
			if (fs::is_directory(p)) {
				for (const auto &entry : fs::directory_iterator(p)) {
					results.push_back(
						Value::String(entry.path().filename().string()));
				}
			} else if (fs::is_regular_file(p)) {
				std::ifstream file(p);
				string line;
				while (std::getline(file, line)) {
					if (!line.empty() && line.back() == '\r')
						line.pop_back();
					results.push_back(Value::String(line));
				}
			} else
				throw FileNotFoundError(
					"Path is not a valid file or directory: " + pathStr, l, c);
			return Value::List(results);
		}, "path:s");
		define("MkDir", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 1)
				throw ArgumentError("MkDir() expects 1 argument (path)", l, c);
			string path = valueToString(args[0]);
			fs::create_directories(path); // already there is fine
			return Value::None();
		}, "path:s");
		define("RmDir", [](const vector<Value> &args, int l, int c) {
			if (args.size() < 1 || args.size() > 2)
				throw ArgumentError(
					"RmDir() expects 2 arguments (path, recursive?)", l, c);
			string path = valueToString(args[0]);
			bool recursive = (args.size() == 2) ? args[1].asBool() : false;
			if (!fs::exists(path))
				throw FileNotFoundError("Directory not found: " + path, l, c);
			if (!fs::is_directory(path))
				throw IOError("cannot remove '" + path + "': not a directory (use Os.Remove for a file)", l, c);
			if (recursive)
				fs::remove_all(path);
			else
				fs::remove(path);
			return Value::None();
		}, "path:s, ?recursive:b");
		define("Cwd", [](const vector<Value> &args, int l, int c) {
			return Value::String(fs::current_path().string());
		}, "");
		define("Cd", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 1)
				throw ArgumentError("Cd() expects 1 argument (path)", l, c);
			string path = valueToString(args[0]);
			try {
				fs::current_path(path);
			} catch (const fs::filesystem_error &e) {
				throw FileNotFoundError("Cannot change directory to: " + path, l,
					c);
			}
			return Value::None();
		}, "path:s");
		define("Rename", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 2)
				throw ArgumentError("Rename() expects 2 arguments (old, new)", l,
					c);
			string oldP = valueToString(args[0]);
			string newP = valueToString(args[1]);
			std::error_code ec;
			if (fs::symlink_status(oldP, ec).type() == fs::file_type::not_found) // the kernel may report EXDEV before ENOENT
				ioFail(ENOENT, "cannot rename", oldP, l, c);
			fs::rename(oldP, newP, ec);
			if (ec)
				ioFail(ec.value(), "cannot rename", oldP, l, c);
			return Value::None();
		}, "old:s, new:s");
		define("Env", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 1)
				throw ArgumentError("Env() expects 1 argument (name)", l, c);
			const char *val = std::getenv(valueToString(args[0]).c_str());
			return val ? Value::String(val) : Value::None();
		}, "name:s");
		define("SetEnv", [](const vector<Value> &args, int l, int c) {
			string name = args[0].asString();
			string val = args[1].asString();
			if (name.empty() || name.find('=') != string::npos)
				throw ValueError("SetEnv() needs a non-empty name without '='", l, c);
#ifdef _WIN32
			_putenv_s(name.c_str(), val.c_str());
#else
			setenv(name.c_str(), val.c_str(), 1);
#endif
			return Value::None();
		}, "name:s, value:s");
		define("Copy", [](const vector<Value> &args, int l, int c) {
			std::error_code ec, ec1, ec2;
			fs::path from = fs::weakly_canonical(args[0].asString(), ec1), to = fs::weakly_canonical(args[1].asString(), ec2);
			if (!ec1 && !ec2 && fs::is_directory(from, ec)) { // a directory copied into itself would recurse until the path is too long
				fs::path rel = to.lexically_relative(from);
				if (!rel.empty() && *rel.begin() != "..")
					throw IOError("cannot copy '" + args[0].asString() + "' into itself ('" + args[1].asString() + "' is inside it)", l, c);
			}
			fs::copy(args[0].asString(), args[1].asString(), fs::copy_options::overwrite_existing | fs::copy_options::recursive, ec);
			if (ec)
				ioFail(ec.value(), "cannot copy", args[0].asString(), l, c);
			return Value::None();
		}, "from:s, to:s");
		define("FileSize", [](const vector<Value> &args, int l, int c) {
			return Value::Int(fs::file_size(args[0].asString()));
		}, "path:s");
		define("IsDir", [](const vector<Value> &args, int l, int c) {
			std::error_code ec;
			return Value::Bool(fs::is_directory(args[0].asString(), ec));
		}, "path:s");
		define("IsFile", [](const vector<Value> &args, int l, int c) {
			std::error_code ec;
			return Value::Bool(fs::is_regular_file(args[0].asString(), ec));
		}, "path:s");
		define("Direct", [](const vector<Value> &args, int l, int c) {
			string cmd = args[0].asString();
			string file = args[1].asString();
			string full_cmd = cmd + " > " + file + " 2>&1";
			return Value::Int(exitStatus(std::system(full_cmd.c_str())));
		}, "command:s, file:s");
		define("Console", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 1)
				throw ArgumentError("Console() expects 1 argument (command)", l, c);
			string cmd = valueToString(args[0]);
			return Value::Int(exitStatus(std::system(cmd.c_str())));
		}, "command:s");
		define("Exec", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 1)
				throw ArgumentError("Exec() expects 1 argument (command)", l, c);
			string cmd = valueToString(args[0]);
			string result = "";
			char buffer[128];
#ifdef _WIN32
			FILE *pipe = _popen(cmd.c_str(), "r");
#else
         FILE* pipe = popen(cmd.c_str(), "r");
#endif
			if (!pipe)
				throw RuntimeError("popen() failed!", l, c);

			while (fgets(buffer, sizeof(buffer), pipe) != nullptr) {
				result += buffer;
			}

#ifdef _WIN32
			_pclose(pipe);
#else
         pclose(pipe);
#endif
			return Value::String(result);
		}, "command:s");
		Value modVal;
		modVal.type = ValueType::CLASS;
		modVal.ref = moduleNamespace;
		if (symbols.empty())
			env->set("Os", modVal, true, true);
	};
	modules["System"] = [](std::shared_ptr<Env> env, const vector<string> &symbols) {
		auto moduleNamespace = std::make_shared<ClassObject>("System");
		moduleNamespace->mro.push_back(moduleNamespace.get());
		auto define = [&](string name, NativeFunc f, const char *spec = nullptr) {
			if (spec)
				f = guardNative("System." + name, spec, f);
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
		define("Exit", [](const vector<Value> &args, int l, int c) {
			if (!args.empty() && (args[0].iVal < 0 || args[0].iVal > 255))
				throw ValueError("System.Exit() status must be between 0 and 255, got " + std::to_string(args[0].iVal), l, c);
			int code = (args.size() > 0) ? (int)args[0].asInt() : 0;
			runExitDestructors(); // live objects are destroyed on exit too
			exit(code);
			return Value::None(); // Never reached
		}, "?code:i");
		define("Args", [](const vector<Value> &args, int l, int c) {
			vector<Value> argsList;
#ifdef _WIN32
			int nArgs;
			LPWSTR *szArglist = CommandLineToArgvW(GetCommandLineW(), &nArgs);
			if (szArglist != NULL) {
				for (int i = 0; i < nArgs; i++) {
					std::wstring ws(szArglist[i]);
					std::string s(ws.begin(), ws.end());
					argsList.push_back(Value::String(s));
				}
				LocalFree(szArglist);
			}
#else
			std::ifstream cmdline("/proc/self/cmdline");
			std::string arg;
			while (std::getline(cmdline, arg, '\0')) {
				argsList.push_back(Value::String(arg));
			}
#endif
			return Value::List(argsList);
		}, "");
		define("ProcessId", [](const vector<Value> &args, int l, int c) {
#ifdef _WIN32
			return Value::Int((int)GetCurrentProcessId());
#else
			return Value::Int((int)getpid());
#endif
		}, "");
		define("Platform", [](const vector<Value> &args, int l, int c) {
#ifdef _WIN32
			return Value::String("windows");
#elif __APPLE__
			return Value::String("macos");
#elif __linux__
			return Value::String("linux");
#else
			return Value::String("unknown");
#endif
		}, "");
		define("Color", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 2)
				throw ArgumentError("Color() expects 2 arguments (text, colorName)",
					l, c);
			string text = valueToString(args[0]);
			string color = valueToString(args[1]);
			string code = "37";
			if (color == "red")
				code = "31";
			else if (color == "green")
				code = "32";
			else if (color == "yellow")
				code = "33";
			else if (color == "blue")
				code = "34";
			else if (color == "magenta")
				code = "35";
			else if (color == "cyan")
				code = "36";
			else if (color == "white")
				code = "37";
			else if (color == "reset")
				code = "0";
			else
				throw ValueError("invalid color '" + color + "'", l, c).help("use one of: red, green, yellow, blue, magenta, cyan, white, reset");
			return Value::String("\033[" + code + "m" + text + "\033[0m");
		}, "text:s, color:s");
		define("Beep", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 2)
				throw ArgumentError(
					"Beep() expects 2 arguments (frequency, duration)", l, c);
			if (args[0].asFloat() <= 0 || args[1].asFloat() <= 0)
				throw ValueError("Frequency or duration should be positive", l, c);
#ifdef _WIN32
			Beep(args[0].asFloat(), args[1].asFloat());
#else
			std::cout << '\a' << std::flush;
#endif
			return Value::None();
		}, "frequency:n, duration:n");
		define("ReadKey", [](const vector<Value> &args, int l, int c) {
			char ch = 0;
#ifdef _WIN32
			// Windows has native getch() in <conio.h>
			ch = _getch();
#else
         struct termios oldt, newt;
         tcgetattr(STDIN_FILENO, &oldt);
         newt = oldt;
         newt.c_lflag &= ~(ICANON | ECHO);
         tcsetattr(STDIN_FILENO, TCSANOW, &newt);
         ch = getchar();
         tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
#endif
			return Value::String(string(1, ch));
		}, "");
		Value modVal;
		modVal.type = ValueType::CLASS;
		modVal.ref = moduleNamespace;
		if (symbols.empty())
			env->set("System", modVal, true, true);
	};
}
