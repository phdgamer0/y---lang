#include "ylang/features.hpp"
#include "ylang/vm.hpp"
#include "objects.hpp"
#include "types.hpp"
#include "ylang/stdlib_args.hpp"
#include "ylang/lib_typed.hpp"
#include "ylang/conc.hpp"
#include <algorithm>
#include <chrono>
#include <climits>
#include <iostream>
#include <sstream>

#ifdef _WIN32
#include <shellapi.h>
#include <windows.h>
#else
#include <dlfcn.h>
#ifdef __APPLE__
#include <crt_externs.h>
#endif
#endif

#ifndef _WIN32
#include <sys/stat.h>
#include <sys/wait.h>
#endif
#include <cerrno>
#include <cstring>

namespace {
// The line for std::system and popen. cmd.exe /c takes off the first and the last quote of a line that starts with one ("C:\\Program Files\\x.exe" "a b"): it gets a pair to take.
#ifdef _WIN32
string shellLine(const string &cmd) { return "\"" + cmd + "\""; }
#else
const string &shellLine(const string &cmd) { return cmd; }
#endif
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
	ylt::io_fail(err, what, path, l, c);
}
} // namespace

void Interpreter::registerIoModules() {
#if YLANG_WITH_FILESTREAM
	registerFileStreamModule(); // src/stdlib/filestream.cpp
#endif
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
					ioFail(e.code().default_error_condition().value(), "cannot access", e.path1().string(), l, c);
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
				fullPath += '/';
			fullPath += name;
			std::ofstream outfile(fullPath, std::ios::app); // append: creates a missing file, leaves an existing one as it is, no check-then-create race
			if (!outfile)
				ioFail(fs::is_directory(loc) ? EACCES : ENOENT, "cannot create file", fullPath, l, c);
			outfile.close();
			return Value::None();
		}, "path:s, name:s");
		define("Remove", [](const vector<Value> &args, int l, int c) {
			if (args.empty() || args.size() > 2)
				throw ArgumentError("Remove() expects (path, missing_ok = false)", l, c);
			string path = valueToString(args[0]);
			std::error_code isdirEc;
			if (fs::is_directory(path, isdirEc))
				throw IOError("cannot remove '" + path + "': is a directory (use Os.RmDir)", l, c);
			if (std::remove(path.c_str()) != 0) {
				if (args.size() == 2 && args[1].asBool() && errno == ENOENT)
					return Value::None(); // missing_ok
				ioFail(errno, "cannot remove", path, l, c);
			}
			return Value::None();
		}, "path:s, ?missing_ok:b");
		define("Exists", [](const vector<Value> &args, int l, int c) {
			if (args.empty() || args.size() > 2)
				throw ArgumentError("Exists() expects (path) or (directory, name)", l, c);
			if (args.size() == 1)
				return Value::Bool(ylt::OsExistsPath(valueToString(args[0]))); // a file or a directory
			return Value::Bool(ylt::OsExists(valueToString(args[0]), valueToString(args[1])));
		}, "path:s, ?name:s");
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
		// Stdlib 2: Os.Walk(dir) = every file below dir (not the directories), as paths that start with dir, sorted; Os.Glob(pattern) with * ? and **; Os.MTime(path) = modification time in seconds, like Time.Now
		auto walkFiles = [](const string &root, int maxDepth, int l, int c) { // maxDepth < 0: every level
			std::error_code ec;
			if (!fs::is_directory(root, ec))
				throw FileNotFoundError("Path is not a directory: " + root, l, c);
			vector<string> found;
			for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; it != end; it.increment(ec)) {
				if (ec)
					break;
				if (maxDepth >= 0 && it.depth() >= maxDepth)
					it.disable_recursion_pending();
				std::error_code e2;
				if (it->is_regular_file(e2))
					found.push_back(it->path().generic_string());
			}
			std::sort(found.begin(), found.end());
			return found;
		};
		define("Walk", [=](const vector<Value> &args, int l, int c) {
			vector<Value> out;
			for (auto &f : walkFiles(valueToString(args[0]), -1, l, c))
				out.push_back(Value::String(f));
			return Value::List(out);
		}, "path:s");
		define("Glob", [=](const vector<Value> &args, int l, int c) {
#if !YLANG_WITH_REGEX
			throw RuntimeError("Os.Glob matches with the Regex engine, which this build left out (cmake -DYLANG_WITH_REGEX=ON, docs/build-flags.md)", l, c);
			return Value::None(); // for the type of the lambda
#else
			string pat = valueToString(args[0]), dot;
			std::replace(pat.begin(), pat.end(), '\\', '/');
			while (pat.compare(0, 2, "./") == 0) { // the names found carry the `./` of the pattern
				dot += "./";
				pat.erase(0, 2);
			}
			size_t wild = pat.find_first_of("*?"), slash = wild == string::npos ? pat.rfind('/') : pat.rfind('/', wild);
			const string prefix = slash == string::npos ? "" : pat.substr(0, slash + 1); // the paths start as the pattern does
			string root = prefix.empty() ? "." : prefix;
			while (root.size() > 1 && root.back() == '/')
				root.pop_back();
			const string rest = pat.substr(prefix.size());
			string rx;
			for (size_t i = prefix.size(); i < pat.size(); i++) {
				char ch = pat[i];
				if (ch == '*' && i + 2 < pat.size() && pat[i + 1] == '*' && pat[i + 2] == '/') { rx += "(?:.*/)?"; i += 2; }
				else if (ch == '*' && i + 1 < pat.size() && pat[i + 1] == '*') { rx += ".*"; i++; }
				else if (ch == '*') rx += "[^/]*";
				else if (ch == '?') rx += "[^/]";
				else rx += ylt::RegexEscape(string(1, ch));
			}
			vector<Value> out;
			std::error_code ec;
			if (!fs::is_directory(root, ec))
				return Value::List(out);
			// without `**` a match lies as many folders down as the pattern has slashes: nothing below that is read
			const int depth = rest.find("**") != string::npos ? -1 : (int)std::count(rest.begin(), rest.end(), '/');
			for (auto &f : walkFiles(root, depth, l, c)) {
				string rel = f.substr(root == "/" ? 1 : root.size() + 1);
				if (ylt::RegexMatch(rx, rel, l, c))
					out.push_back(Value::String(dot + prefix + rel));
			}
			return Value::List(out);
#endif
		}, "pattern:s");
		define("MTime", [](const vector<Value> &args, int l, int c) {
			std::error_code ec;
#ifndef _WIN32
			struct stat st; // C++17 converts between the file clock and the system clock only by reading both, so two calls for one file would differ
			if (::stat(args[0].asString().c_str(), &st) != 0) {
				ec.assign(errno, std::generic_category());
				throw FileNotFoundError("cannot stat '" + args[0].asString() + "': " + ec.message(), l, c);
			}
#ifdef __APPLE__
			return Value::Float((double)st.st_mtimespec.tv_sec + (double)st.st_mtimespec.tv_nsec / 1e9);
#else
			return Value::Float((double)st.st_mtim.tv_sec + (double)st.st_mtim.tv_nsec / 1e9);
#endif
#else
			auto t = fs::last_write_time(valueToString(args[0]), ec);
			if (ec)
				throw FileNotFoundError("cannot stat '" + valueToString(args[0]) + "': " + ec.message(), l, c);
			auto sys = std::chrono::time_point_cast<std::chrono::system_clock::duration>(t - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
			return Value::Float(std::chrono::duration<double>(sys.time_since_epoch()).count()); // seconds since the epoch, as Time.Now
#endif
		}, "path:s");
		define("MkDir", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 1)
				throw ArgumentError("MkDir() expects 1 argument (path)", l, c);
			string path = valueToString(args[0]);
			fs::create_directories(path); // already there is fine
			return Value::None();
		}, "path:s");
		define("RmDir", [](const vector<Value> &args, int l, int c) {
			if (args.empty() || args.size() > 2)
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
		define("Cwd", [](const vector<Value> &/*args*/, int /*l*/, int /*c*/) {
			return Value::String(ylt::OsCwd());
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
				ioFail(ec.default_error_condition().value(), "cannot rename", oldP, l, c);
			return Value::None();
		}, "src:s, dst:s");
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
			{
				const string src = args[0].asString(), dst = args[1].asString();
				concOffload([&] { fs::copy(src, dst, fs::copy_options::overwrite_existing | fs::copy_options::recursive, ec); }, l, c); // helper thread while other tasks run
			}
			if (ec)
				ioFail(ec.default_error_condition().value(), "cannot copy", args[0].asString(), l, c);
			return Value::None();
		}, "src:s, dst:s");
		define("FileSize", [](const vector<Value> &args, int l, int c) {
			return Value::Int(ylt::OsFileSize(args[0].asString(), l, c));
		}, "path:s");
		define("IsDir", [](const vector<Value> &args, int /*l*/, int /*c*/) {
			return Value::Bool(ylt::OsIsDir(args[0].asString()));
		}, "path:s");
		define("IsFile", [](const vector<Value> &args, int /*l*/, int /*c*/) {
			return Value::Bool(ylt::OsIsFile(args[0].asString()));
		}, "path:s");
		define("Direct", [](const vector<Value> &args, int /*l*/, int /*c*/) {
			string cmd = args[0].asString();
			string file = args[1].asString();
			string full_cmd = cmd + " > " + file + " 2>&1";
			const long long code = exitStatus(std::system(shellLine(full_cmd).c_str()));
			concTurnDue();
			return Value::Int(code);
		}, "command:s, file:s");
		define("Console", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 1)
				throw ArgumentError("Console() expects 1 argument (command)", l, c);
			string cmd = valueToString(args[0]);
			const long long code = exitStatus(std::system(shellLine(cmd).c_str()));
			concTurnDue();
			return Value::Int(code);
		}, "command:s");
		define("Exec", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 1)
				throw ArgumentError("Exec() expects 1 argument (command)", l, c);
			string cmd = valueToString(args[0]);
			string result;
			char buffer[4096];
#ifdef _WIN32
			FILE *pipe = _popen(shellLine(cmd).c_str(), "r");
#else
         FILE* pipe = popen(cmd.c_str(), "r");
#endif
			if (!pipe)
				throw RuntimeError("popen() failed!", l, c);

			for (size_t n; (n = fread(buffer, 1, sizeof buffer, pipe)) > 0;) // (fgets loses what follows a NUL byte)
				result.append(buffer, n);

#ifdef _WIN32
			_pclose(pipe);
#else
         pclose(pipe);
#endif
			concTurnDue();
			return Value::String(result);
		}, "command:s");
		// D172: Os.Run(command) -> (out, err, code): what the command printed on stdout and on stderr, and its exit status (Exec keeps returning stdout only)
		define("Run", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 1)
				throw ArgumentError("Run() expects 1 argument (command)", l, c);
			string cmd = valueToString(args[0]);
			std::error_code ec;
			static unsigned counter = 0;
			fs::path errFile = fs::temp_directory_path(ec) / ("ymm_run_" + std::to_string(ylt::SysProcessId()) + "_" + std::to_string(++counter) + ".err");
			string out, err;
			char buffer[512];
#ifdef _WIN32
			FILE *pipe = _popen(("(" + cmd + ") 2>\"" + errFile.string() + "\"").c_str(), "r");
#else
			FILE *pipe = popen(("(" + cmd + "\n) 2>'" + errFile.string() + "'").c_str(), "r");
#endif
			if (!pipe)
				throw RuntimeError("popen() failed!", l, c);
			size_t n;
			while ((n = fread(buffer, 1, sizeof buffer, pipe)) > 0)
				out.append(buffer, n);
#ifdef _WIN32
			long long code = _pclose(pipe);
#else
			long long code = exitStatus(pclose(pipe));
#endif
			concTurnDue();
			{
				std::ifstream in(errFile, std::ios::binary);
				std::ostringstream ss;
				ss << in.rdbuf();
				err = ss.str();
			}
			fs::remove(errFile, ec);
			return Value::Tuple({Value::String(out), Value::String(err), Value::Int(code)});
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
			int code = (!args.empty()) ? (int)args[0].asInt() : 0;
			runExitDestructors(); // live objects are destroyed on exit too
			exit(code);
			return Value::None(); // Never reached
		}, "?code:i");
		// Stdlib 2: the words after the script, nothing else (no script path, no leading `--`)
		define("Argv", [](const vector<Value> &/*args*/, int /*l*/, int /*c*/) {
			vector<Value> words;
			size_t i = 2;
			if (i < g_scriptArgs.size() && g_scriptArgs[i] == "--")
				i++;
			for (; i < g_scriptArgs.size(); i++)
				words.push_back(Value::String(g_scriptArgs[i]));
			return Value::List(words);
		}, "");
		define("Args", [](const vector<Value> &/*args*/, int /*l*/, int /*c*/) {
			vector<Value> argsList;
			// ruling 5 (2026-12-14): [script path, user arguments...]; the interpreter's own name and flags are not part of it
			if (!g_scriptArgs.empty()) {
				for (size_t i = 1; i < g_scriptArgs.size(); i++)
					argsList.push_back(Value::String(g_scriptArgs[i]));
				return Value::List(argsList);
			}
			// a native program has no script: the raw command line (executable first) until a later stage unifies it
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
#elif defined(__APPLE__)
			// macOS has no /proc: the C runtime keeps argc/argv
			int nArgs = *_NSGetArgc();
			char **av = *_NSGetArgv();
			for (int i = 0; i < nArgs; i++)
				argsList.push_back(Value::String(av[i]));
#else
			std::ifstream cmdline("/proc/self/cmdline");
			std::string arg;
			while (std::getline(cmdline, arg, '\0')) {
				argsList.push_back(Value::String(arg));
			}
#endif
			return Value::List(argsList);
		}, "");
		define("ProcessId", [](const vector<Value> &/*args*/, int /*l*/, int /*c*/) {
			return Value::Int(ylt::SysProcessId());
		}, "");
		define("Platform", [](const vector<Value> &/*args*/, int /*l*/, int /*c*/) {
			return Value::String(ylt::SysPlatform());
		}, "");
		define("Color", [](const vector<Value> &args, int l, int c) {
			if (args.size() != 2)
				throw ArgumentError("Color() expects 2 arguments (text, colorName)",
					l, c);
			string text = valueToString(args[0]);
			string color = valueToString(args[1]);
			return Value::String(ylt::SysColor(text, color, l, c));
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
		}, "freq:n, ms:n");
		define("ReadKey", [](const vector<Value> &/*args*/, int l, int c) {
			int ch = 0;
#ifdef _WIN32
			DWORD mode;
			if (GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode)) ch = _getch(); // a key of the console, without echo
			else ch = getchar(); // a pipe or a file: _getch() would wait for the console
#else
         struct termios oldt, newt;
         tcgetattr(STDIN_FILENO, &oldt);
         newt = oldt;
         newt.c_lflag &= ~(ICANON | ECHO);
         tcsetattr(STDIN_FILENO, TCSANOW, &newt);
         ch = getchar();
         tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
#endif
         if (ch == EOF) {
            clearerr(stdin); // a terminal can give more keys after Ctrl+D
            throw EOFError("input ended: no more keys to read", l, c);
         }
			return Value::String(string(1, (char)ch));
		}, "");
		// D172: System.stdin / stdout / stderr, objects like a FileStream handle: stdout and stderr write(text), write_line(text) and flush(); stdin has
		// read_line() (EOFError at the end, like input()), read() and lines(). They go through the same std::cout / std::cin that print, println and input
		// use, so the order of everything written is the order of the calls; each call is one write (a whole line is never split).
		{
			static std::shared_ptr<ClassObject> outCls, inCls;
			static Value outV, errV, inV;
			if (!outCls) {
				outCls = std::make_shared<ClassObject>("OutStream");
				outCls->mro.push_back(outCls.get());
				inCls = std::make_shared<ClassObject>("InStream");
				inCls->mro.push_back(inCls.get());
				auto fdOf = [](const vector<Value> &args) { return static_cast<InstanceObject *>(args[0].ref.get())->fields["fd"].asInt(); };
				auto put = [fdOf](const vector<Value> &args, const string &text) {
					if (fdOf(args) == 2) {
						std::cerr.write(text.data(), (std::streamsize)text.size()); // cerr is tied to cout: the text written before is out first
						std::cerr.flush();
					} else
						std::cout.write(text.data(), (std::streamsize)text.size());
				};
				auto method = [](std::shared_ptr<ClassObject> &cls, const string &name, const char *spec, NativeFunc f) {
					cls->methods[name] = ClassObject::MethodInfo{Value::Native(guardNative("System." + string(cls->name) + "." + name, spec, f)), AccessLevel::PUBLIC};
				};
				method(outCls, "write", "self:a, cls:a, text:a", [put](const vector<Value> &args, int, int) -> Value {
					put(args, valueToString(args[2]));
					return Value::None();
				});
				method(outCls, "write_line", "self:a, cls:a, ?text:a", [put](const vector<Value> &args, int, int) -> Value {
					put(args, (args.size() > 2 ? valueToString(args[2]) : string()) + "\n");
					return Value::None();
				});
				method(outCls, "flush", "self:a, cls:a", [fdOf](const vector<Value> &args, int, int) -> Value {
					if (fdOf(args) == 2)
						std::cerr.flush();
					else
						std::cout.flush();
					return Value::None();
				});
				method(inCls, "read_line", "self:a, cls:a", [](const vector<Value> &, int l, int c) -> Value {
					std::cout.flush();
					if (g_concActive && !concStdinBuffered())
						concWaitFd(0, false, l, c);
					if (std::cin.fail())
						std::cin.clear();
					string line;
					if (!std::getline(std::cin, line))
						throw EOFError("input ended: no more lines to read", l, c);
					return Value::String(line);
				});
				method(inCls, "read", "self:a, cls:a", [](const vector<Value> &, int l, int c) -> Value {
					std::cout.flush();
					if (g_concActive && !concStdinBuffered())
						concWaitFd(0, false, l, c);
					if (std::cin.fail())
						std::cin.clear();
					std::ostringstream all;
					all << std::cin.rdbuf();
					std::cin.clear();
					return Value::String(all.str());
				});
				method(inCls, "lines", "self:a, cls:a", [](const vector<Value> &, int l, int c) -> Value {
					std::cout.flush();
					if (g_concActive && !concStdinBuffered())
						concWaitFd(0, false, l, c);
					if (std::cin.fail())
						std::cin.clear();
					vector<Value> out;
					string line;
					while (std::getline(std::cin, line))
						out.push_back(Value::String(line));
					std::cin.clear();
					return Value::List(out);
				});
				auto make = [](std::shared_ptr<ClassObject> &cls, int fd) {
					auto inst = std::make_shared<InstanceObject>(cls.get());
					inst->fields["fd"] = Value::Int(fd);
					Value v;
					v.type = ValueType::INSTANCE;
					v.ref = inst;
					return v;
				};
				inV = make(inCls, 0);
				outV = make(outCls, 1);
				errV = make(outCls, 2);
			}
			moduleNamespace->staticFields["stdin"] = inV;
			moduleNamespace->staticFields["stdout"] = outV;
			moduleNamespace->staticFields["stderr"] = errV;
		}
		Value modVal;
		modVal.type = ValueType::CLASS;
		modVal.ref = moduleNamespace;
		if (symbols.empty())
			env->set("System", modVal, true, true);
	};
}
