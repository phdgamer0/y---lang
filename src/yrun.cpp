#ifndef REPLXX_STATIC
#define REPLXX_STATIC
#endif
#include "ylang/features.hpp"
#include "capture_check.hpp"
#include "strict_generic.hpp"
#include "installed_ymm.hpp"
#include <set>
#include <cstdio>
#include <cstring>
#include <replxx.hxx>
#include "ylang/std_ymm.hpp"
#include "ylang/assembler.hpp"
#include "ylang/fixed_kinds.hpp"
#include "ylang/compiler.hpp"
#include "ylang/diagnostics.hpp"
#include "ylang/linter.hpp"
#include "ylang/explain.hpp"
#include "ylang/pystring.h"
#include "ylang/serialization.hpp"
#include "ylang/strict_check.hpp"
const std::vector<std::string> &builtinMethodNames(const std::string &kind);
#include "ylang/transpiler.hpp"
#include "ylang/strict_emit.hpp"
#include "ylang/vm.hpp"
#include "ylang/conc.hpp"
#include <cerrno>
#include <chrono>
#include <thread>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#ifndef _WIN32
#include <exception>
#include <pthread.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#else
#include <io.h>
#include <process.h>
#endif

// Runs a program from an argument vector (no shell, so a path with `$(...)`, quotes, `;` or newlines is just an argument).
// Returns the exit status, or -1 when it could not be started. quiet: stdout and stderr go to /dev/null.
// generics 7: `#constraint Name = ...` still works; `ymm fix` rewrites the line to `define type Name = ...` (a hint: not an error under --release)
static void addOldConstraintHints(std::vector<Diagnostic> &diags, const Parser &parser) {
	for (auto &oc : parser.oldConstraints) {
		Diagnostic g;
		g.severity = Severity::Warning;
		g.kind = "old-constraint";
		g.title = "`#constraint " + oc.name + "` is the older spelling of `define type " + oc.name + "`";
		g.line = oc.line;
		g.col = oc.col;
		g.focus = "#constraint";
		g.label = "older spelling";
		g.helps.push_back("write `define type " + oc.name + " = ...`: the same right side, and the name also works as a type where it names one (`ymm fix` rewrites the line)");
		g.fixes.push_back({oc.line, oc.col, "#constraint", "define type", "write `define type`"});
		for (auto &c : oc.commas) g.fixes.push_back({c.first, c.second, ",", " and", "`and` joins the `has` items in a type name"});
		diags.push_back(std::move(g));
	}
}

#ifdef _WIN32
// One argument in quotes: `"` gets a backslash, and backslashes in front of a quote are doubled (C:\\dir\\ must not swallow the closing one).
static std::string quoteArg(const std::string &a) {
	std::string q = "\"";
	size_t slashes = 0;
	for (char c : a) {
		if (c == '"') q.append(slashes + 1, '\\');
		slashes = c == '\\' ? slashes + 1 : 0;
		q += c;
	}
	return q.append(slashes, '\\') + "\"";
}
#endif
static int runArgv(const std::vector<std::string> &args, bool quiet) {
	std::cout.flush();
#ifdef _WIN32
	std::vector<std::string> quoted; // _spawnvp does not quote
	for (const std::string &a : args) quoted.push_back(quoteArg(a));
	std::vector<const char *> qv;
	for (const std::string &a : quoted) qv.push_back(a.c_str());
	qv.push_back(nullptr);
	int saved[2] = {-1, -1};
	if (int nul = quiet ? _open("NUL", _O_WRONLY) : -1; nul >= 0) {
		for (int fd : {1, 2}) { saved[fd - 1] = _dup(fd); _dup2(nul, fd); }
		_close(nul);
	}
	const int rc = (int)_spawnvp(_P_WAIT, args[0].c_str(), qv.data());
	for (int fd : {1, 2})
		if (saved[fd - 1] >= 0) { _dup2(saved[fd - 1], fd); _close(saved[fd - 1]); }
	return rc;
#else
	std::vector<char *> av;
	av.reserve(args.size());
	for (const std::string &a : args)
		av.push_back(const_cast<char *>(a.c_str()));
	av.push_back(nullptr);
	pid_t pid = fork();
	if (pid < 0) return -1;
	if (pid == 0) {
		if (quiet) {
			int dn = open("/dev/null", O_WRONLY);
			if (dn >= 0) { dup2(dn, 1); dup2(dn, 2); }
		}
		execvp(av[0], av.data());
		_exit(127);
	}
	int st = 0;
	if (waitpid(pid, &st, 0) < 0) return -1;
	return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
#endif
}
// The CMake this build was configured with: an older one on PATH cannot open its files (Visual Studio 2026 needs CMake 4.2).
static std::string cmakeProgram() {
	std::error_code ec;
	return std::filesystem::exists(YLANG_CMAKE, ec) ? YLANG_CMAKE : "cmake";
}
// like runArgv, but returns what the program wrote to stdout and stderr (merged); status -1 when it could not be started
static std::string runArgvCapture(const std::vector<std::string> &args, int &status) {
	std::string out;
	status = -1;
#ifdef _WIN32
	std::string cmd = "\""; // cmd.exe takes off the first and the last quote
	for (const std::string &a : args) cmd += quoteArg(a) + " ";
	cmd += "\" 2>&1";
	std::cout.flush();
	FILE *f = _popen(cmd.c_str(), "r");
	if (!f) return out;
	char buf[4096];
	size_t n;
	while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
	status = _pclose(f);
#else
	std::vector<char *> av;
	av.reserve(args.size());
	for (const std::string &a : args)
		av.push_back(const_cast<char *>(a.c_str()));
	av.push_back(nullptr);
	int fds[2];
	if (pipe(fds) != 0) return out;
	std::cout.flush();
	pid_t pid = fork();
	if (pid < 0) return out;
	if (pid == 0) {
		dup2(fds[1], 1);
		dup2(fds[1], 2);
		close(fds[0]);
		close(fds[1]);
		execvp(av[0], av.data());
		_exit(127);
	}
	close(fds[1]);
	char buf[4096];
	ssize_t n;
	while ((n = read(fds[0], buf, sizeof buf)) > 0) out.append(buf, (size_t)n);
	close(fds[0]);
	int st = 0;
	if (waitpid(pid, &st, 0) >= 0) status = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
#endif
	return out;
}
// --deterministic=A..B: the program runs once per seed (a new process each: a program leaves global state behind); the first seed that fails is reported
static int runSeedRange(int argc, char **argv, int scriptAt, unsigned long long first, unsigned long long last) {
	for (unsigned long long seed = first; seed <= last; seed++) {
		std::vector<std::string> cmd;
		for (int i = 0; i < argc; i++) {
			std::string a = argv[i];
			cmd.push_back(i > 0 && i < scriptAt && a.compare(0, 16, "--deterministic=") == 0 ? "--deterministic=" + std::to_string(seed) : a);
		}
		int st = 0;
		std::string out = runArgvCapture(cmd, st);
		if (st != 0) {
			std::string what = "exit status " + std::to_string(st);
			size_t at = out.find("error[");
			if (at != std::string::npos) { // error[E0017 TypeError]: message
				size_t sp = out.find(' ', at), rb = out.find("]: ", at);
				size_t eol = out.find('\n', rb);
				if (sp != std::string::npos && rb != std::string::npos && sp < rb)
					what = out.substr(sp + 1, rb - sp - 1) + ": " + out.substr(rb + 3, eol == std::string::npos ? std::string::npos : eol - rb - 3);
			}
			std::cout << "seed " << seed << " failed: " << what << "\n";
			return 1;
		}
		if (seed == last) break; // (a range ending at the largest unsigned value must not wrap)
	}
	std::cout << "seeds " << first << ".." << last << ": all passed\n";
	return 0;
}
static std::string joinArgs(const std::vector<std::string> &args) {
	std::string r;
#ifdef _WIN32 // cmd.exe knows no single quotes
	for (const std::string &a : args) r += (r.empty() ? "" : " ") + (a.find_first_of(" \t\"&|<>^();") == std::string::npos ? a : quoteArg(a));
#else
	for (const std::string &a : args) r += (r.empty() ? "'" : " '") + a + "'";
#endif
	return r;
}

// The transpiler recurses once per nesting level of an expression (a 4,000-term sum is 4,000 levels deep): run it on a thread with a big stack.
static void onBigStack(const std::function<void()> &f) {
#ifdef _WIN32
	f();
#else
	struct Job {
		const std::function<void()> *f;
		std::exception_ptr error;
	} job{&f, nullptr};
	pthread_attr_t attr;
	pthread_t th;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, (size_t)1 << 29);
	auto body = [](void *a) -> void * {
		auto *j = static_cast<Job *>(a);
		try {
			(*j->f)();
		} catch (...) {
			j->error = std::current_exception();
		}
		return nullptr;
	};
	if (pthread_create(&th, &attr, body, &job) != 0) {
		pthread_attr_destroy(&attr);
		f();
		return;
	}
	pthread_join(th, nullptr);
	pthread_attr_destroy(&attr);
	if (job.error) std::rethrow_exception(job.error);
#endif
}

static const char *VERSION_TEXT = "y-- 1.0.0";
static void printUsage(std::ostream &out) {
	out << VERSION_TEXT << "\n\n"
		 << "usage: ymm                          start the interactive shell\n"
		 << "       ymm file.ymm [args...]       run a program\n"
		 << "       ymm -c file.ymm              compile to file.ymc (in the current directory)\n"
		 << "       ymm -c -h file.ymm           compile to the readable file.yb\n"
		 << "       ymm --emit-cpp file.ymm [-o out.cpp]   write the C++ only, do not compile\n"
		 << "       ymm -t file.ymm [-o out]     transpile to C++ and build a native executable (default name: file)\n"
		 << "       ymm -t --static file.ymm     the same with the core and the imported libraries linked in: one file that needs no y-- installation\n"
		 << "       ymm --quiet file.ymm        no \"Program finished successfully\" line on stderr (also YMM_QUIET=1)\n"
		 << "       ymm --release -c|-t file.ymm warnings are errors; fixed-width overflow wraps instead of raising\n"
		 << "       ymm --int-overflow=bigint|raise|wrap --emit-cpp|-t file.ymm   native strict code only: a plain `int` that leaves 64 bits becomes a bigint\n"
		 << "                                    (default, the VM's rule), raises OverflowError, or wraps (two's complement); `bigint` variables are unchanged\n"
		 << "       ymm --strict-report -t file.ymm   say on stderr whether a strict file took the native backend\n"
		 << "       ymm file.ymc|file.yb         run a compiled program\n"
		 << "       ymm fix file.ymm             apply the suggestions of the diagnostics to the file\n"
		 << "       ymm fix --dry-run file.ymm   show what `fix` would change\n"
		 << "       ymm strictify file.ymm       convert a dynamic program to #mode=strict (ymm strictify --help)\n"
		 << "       ymm explain E0012            explain an error code, an error type or a lint in depth\n"
		 << "       ymm explain                  list every error code and lint\n"
		 << "       ymm --max-depth N file.ymm   allow N nested calls before RecursionError (default 20000; also ymm.json\n"
		 << "                                    \"max_call_depth\" next to the program, or the environment variable YMM_MAX_DEPTH)\n"
		 << "       ymm -D NAME[=value] file.ymm define NAME for <<ifdef>> / <<if>> (also ymm.json \"defines\": {\"NAME\": value})\n"
		 << "       ymm --deterministic=SEED file.ymm   run tasks with seeded scheduling and a virtual clock (SEED..SEED2: one run per seed, report the first failure)\n"
		 << "       ymm --workers=N -t file.ymm   worker threads of a native program that uses tasks (default: hardware threads; the VM and --deterministic use one; YMM_WORKERS overrides at run time)\n"
		 << "       ymm --task-stack=BYTES --task-budget=N --cleanup-grace=SECONDS file.ymm   task value stack (65536), loop turns before another task runs (10000), cleanup limit (5)\n"
		 << "       ymm -h, --help               show this help\n"
		 << "       ymm --version                show the version\n";
}
void ymm_highlighter(std::string const &input, replxx::Replxx::colors_t &colors);
void runREPL();
struct ASTCleaner {
	std::vector<Stmt *> &program;
	~ASTCleaner() {
		for (Stmt *stmt : program) {
			delete stmt;
		}
		program.clear();
	}
};

// Union parameters of plain values (src/strict_union_copies.cpp): emits the program with one copy of each such function per member type. It works on its own parse,
// so the caller still has the program as written when there is nothing to copy or the copies do not check or are outside the native subset (false).
static bool emitUnionCopies(const vector<Token> &lexed, Interpreter &interp, const std::string &file, const std::string &stem, std::string &cpp) {
	if (const char *off = std::getenv("YMM_UNION_COPIES"); off && std::string(off) == "0") return false; // to compare with and without
	std::set<std::string> skip;
	for (int round = 0; round < 4; round++) {
		auto tokens = lexed;
		Parser parser(tokens);
		parser.checkFallOff = false;
		parser.strictFile = true;
		parser.keepUnionSrc = true;
		vector<Stmt *> parsed, emitted; // not freed: the instances share nodes with it
		while (!parser.isAtEnd())
			if (Stmt *st = parser.parseStmtRecovering()) parsed.push_back(st);
		if (!parser.errors.empty()) break;
		auto copied = markUnionCopies(parsed, tokens, skip);
		if (copied.empty()) break;
		capchk::desugarNestedCaptures(parsed, true);
		StrictOptions mo;
		mo.file = file;
		for (auto &kv : interp.env->vars) mo.knownBuiltins.push_back(kv.first);
		mo.mono = true;
		mo.monoOut = &emitted;
		auto errors = strictTypeCheck(parsed, mo);
		if (std::getenv("YMM_UNION_STATS")) {
			for (auto &u : copied) std::cerr << "union-copies: " << u.name << "\n";
			for (auto &d : errors) std::cerr << "union-copies: refused " << d.line << ":" << d.col << " " << d.title << "\n";
		}
		if (errors.empty()) {
			std::string why;
			bool ok = strictEmitCpp(emitted, stem, cpp, why);
			if (!ok && std::getenv("YMM_UNION_STATS")) std::cerr << "union-copies: not native: " << why << "\n";
			if (ok) return true;
			break;
		}
		auto drop = unionCopiesToDrop(errors, copied);
		skip.insert(drop.begin(), drop.end());
	}
	gen::reset({}); // the registry of generics forgets the copies
	return false;
}

static bool g_quiet = false; // --quiet / YMM_QUIET: no "Program finished successfully" line
// Runs the top-level code, then main() if the program defines one. Shared by .ymm, .ymc and .yb.
static void runProgram(Chunk &chunk, VM &vm, const std::vector<std::string> &scriptArgs) {
	auto start = std::chrono::steady_clock::now();
	g_scriptArgs = scriptArgs;
	// an error escaping the program still gets the survivors destroyed (the VM is still alive here)
	struct CrashGuard {
		~CrashGuard() {
			if (std::uncaught_exceptions())
				try { runExitDestructors(); } catch (...) {} // no memory for them either: the first error is the one to report
		}
	} crashGuard;
	vm.run(chunk);
	if (!vm.globals->exists("main")) {
		runExitDestructors();
		return;
	}
	Value mainVal = vm.globals->get("main");
	// two `main`s with the same parameters are overloads: neither can be picked, and nothing would run
	if (mainVal.type != ValueType::FUNCTION)
		throw RuntimeError("'main' is not a single function", 0, 0)
			.help("define exactly one `define function main(): { ... }`; a second main (or `let main`) replaces or clashes with the first");
	{
		Chunk bootChunk;
		ByteCodeCompiler bootCompiler(&bootChunk);
		int passedArgs = 0;
		// main() gets nothing; main(*args) gets the script path and each word separately;
		// main(args) gets ONE list holding only the words after the script path (empty when there are none)
		auto &mainParams = static_cast<FunctionObject *>(mainVal.ref.get())->params;
		if (!mainParams.empty() && mainParams[0].isVariadic) {
			for (size_t i = 1; i < scriptArgs.size(); i++) {
				bootCompiler.emitConstant(Value::String(scriptArgs[i]), 0, 0);
				passedArgs++;
			}
		} else if (!mainParams.empty()) {
			std::vector<Value> words;
			for (size_t i = 2; i < scriptArgs.size(); i++)
				words.push_back(Value::String(scriptArgs[i]));
			bootCompiler.emitConstant(Value::List(words), 0, 0);
			passedArgs = 1;
		}
		bootCompiler.emitIdentifier(OpCode::OP_GET_VAR, "main", 0, 0);
		bootCompiler.emitByte(OpCode::OP_CALL, 0, 0);
		bootCompiler.chunk->write((uint8_t)passedArgs, 0, 0);
		bootCompiler.emitByte(OpCode::OP_POP, 0, 0);
		bootCompiler.emitByte(OpCode::OP_NOTYPE, 0, 0);
		bootCompiler.emitByte(OpCode::OP_RETURN, 0, 0);
		try {
			vm.run(bootChunk);
		} catch (LangError &e) {
			// binding main's parameters fails before any line runs: point at the main definition (its last emitted op)
			auto *mainFn = static_cast<FunctionObject *>(mainVal.ref.get());
			if (e.line == 0 && e.type != "AggregateError" && mainFn->chunk && !mainFn->chunk->lines.empty()) {
				e.line = mainFn->chunk->lines.back();
				e.col = mainFn->chunk->columns.back();
			}
			throw;
		}
	}
	concFinishMain(); // tasks nobody joined end here; a failure among them is raised
	runExitDestructors(); // before the "finished" line
	std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
	if (!g_quiet) { // the status line goes to stderr, after the program's own stdout is out (so a pipe sees them in order)
		std::cout.flush();
		std::cerr << "Program finished successfully in " << elapsed.count() << " seconds with code 0\n";
	}
	vm.globals->clear();
}

static void setupVM(VM &vm, Interpreter &interp) {
	vm.globals = interp.env;
	vm.methodResolver = [&interp](MethodCallExpr *m) { return interp.Resolve_methods(m); };
	vm.importResolver = [&interp](std::string libName, std::vector<std::string> symbols, std::shared_ptr<Env> targetEnv) {
		interp.resolveImport(libName, symbols, targetEnv);
	};
}

// `ymm fix file.ymm`: applies every suggestion the diagnostics carry, again and again until none is left
static int fixCommand(const std::string &path, bool dryRun, const std::string &onlyKind = "") {
	std::string name = std::filesystem::path(path).filename().string();
	std::ifstream in(path, std::ios::binary);
	if (!in || std::filesystem::path(path).extension() != ".ymm") {
		std::cerr << "FATAL ERROR: ymm fix needs a readable .ymm source file, got '" << path << "'\n";
		return 1;
	}
	std::stringstream ss;
	ss << in.rdbuf();
	in.close();
	std::string code = ss.str();
	if (code.compare(0, 3, "\xEF\xBB\xBF") == 0) code.erase(0, 3); // columns count from the first letter
	lexSourcePath = path;
	int applied = 0, syntaxErrors = 0;
	for (int round = 0; round < 20; round++) {
		lexErrors.clear();
		PragmaInfo pragma = scanPragma(code);
		auto tokens = tokenize(pragma.cleaned);
		Parser parser(tokens);
		parser.checkFallOff = !pragma.strict;
		parser.strictFile = pragma.strict;
		parser.moduleFile = pragma.module;
		vector<Stmt *> program;
		ASTCleaner cleanup_guard{program};
		while (!parser.isAtEnd())
			if (Stmt *st = parser.parseStmtRecovering())
				program.push_back(st);
		std::vector<Diagnostic> diags = pragmaDiagnostics(pragma.errors);
		for (const auto &e : lexErrors)
			diags.push_back(toDiagnostic(e, false));
		for (const auto &e : parser.errors)
			diags.push_back(toDiagnostic(e, false));
		syntaxErrors = (int)diags.size() + parser.droppedErrors;
		if (diags.empty()) {
			Interpreter interp;
			std::vector<std::string> known;
			for (auto &kv : interp.env->vars)
				known.push_back(kv.first);
			lintModuleFile = pragma.module;
			lintStrictFile = pragma.strict;
			diags = lintProgram(program, known);
			addOldConstraintHints(diags, parser);
			if (pragma.strict)
				for (auto &d : strictCheck(program))
					diags.push_back(std::move(d)); // their fixes (`=` to `:=`) are applied like the lints'
		}
		std::vector<std::string> lines;
		for (size_t start = 0; start <= code.size();) {
			size_t end = code.find('\n', start);
			lines.push_back(code.substr(start, end == std::string::npos ? std::string::npos : end - start));
			if (end == std::string::npos)
				break;
			start = end + 1;
		}
		int now = 0;
		bool renames = false; // a rename can make a "never read" variable used: fix those on the next round
		for (const auto &d : diags)
			renames |= d.kind == "undefined-name" && !d.fixes.empty();
		for (const auto &d : diags)
			for (const auto &f : d.fixes) {
				if (renames && d.kind == "unused-variable")
					continue;
				if (!onlyKind.empty() && d.kind != onlyKind) // `--only=bare-named-argument`: the one kind of fix (the conversion of a whole tree to the % form)
					continue;
				if (f.line < 1 || f.line > (int)lines.size())
					continue;
				std::string before = lines[f.line - 1];
				if (!applyFix(lines[f.line - 1], f))
					continue;
				now++;
				std::cout << name << ":" << f.line << ": " << d.kind << ": " << f.what << "\n  - " << before << "\n  + " << lines[f.line - 1] << "\n";
			}
		if (now == 0)
			break;
		applied += now;
		code.clear();
		for (size_t i = 0; i < lines.size(); i++)
			code += (i ? "\n" : "") + lines[i];
	}
	if (applied == 0)
		std::cout << name << ": nothing to fix\n";
	else if (dryRun)
		std::cout << name << ": " << applied << " fix" << (applied == 1 ? "" : "es") << " available (dry run: the file is unchanged)\n";
	else {
		std::ofstream out(path, std::ios::binary | std::ios::trunc);
		out << code << std::flush;
		if (!out) {
			std::cerr << "FATAL ERROR: cannot write " << path << "\n";
			return 1;
		}
		std::cout << name << ": applied " << applied << " fix" << (applied == 1 ? "" : "es") << "\n";
	}
	if (syntaxErrors > 0)
		std::cout << name << ": " << syntaxErrors << " syntax error" << (syntaxErrors == 1 ? "" : "s") << " left to fix by hand (run `ymm " << name << "` to see them)\n";
	return 0;
}

// `ymm -t` without the source tree: the headers and the core library are looked for next to the executable first
// (`<exe dir>/../include` or `<exe dir>/include`; `<exe dir>` or `<exe dir>/../lib`, as `cmake --install` lays them out).
// YMM_TEST_NO_SOURCE_TREE=1 makes the compiled-in build paths unusable (a test hook).
#ifdef _WIN32
#define EXE_SUFFIX ".exe"
#else
#define EXE_SUFFIX ""
#endif
// `ymm strictify file.ymm...` (docs/strictify.md): runs tools/strictify/strictify.ymm, a strict y-- program, on this same ymm.
// Looked for, in order: $YMM_STRICTIFY (a .ymm script or a native build of it), a native `ymm-strictify` next to ymm, the script in
// <ymm dir>/../share/ymm/tools/strictify/ (cmake --install), next to ymm, or in the source tree this ymm was built from.
static int strictifyCommand(int argc, char *argv[]) {
	namespace fs = std::filesystem;
	std::error_code ec;
	const fs::path exe = selfPath(), dir = exe.parent_path();
	fs::path found;
	bool native = false;
	const char *env = getenv("YMM_STRICTIFY");
	if (env && *env) {
		found = env;
		native = found.extension() != ".ymm";
	} else {
		for (const char *n : {"ymm-strictify", "ymm-strictify.exe"})
			if (found.empty() && fs::is_regular_file(dir / n, ec)) { found = dir / n; native = true; }
		std::vector<fs::path> where = {dir / ".." / "share" / "ymm" / "tools" / "strictify" / "strictify.ymm", dir / "strictify.ymm"};
#ifdef YLANG_SOURCE_DIR
		where.push_back(fs::path(YLANG_SOURCE_DIR) / "tools" / "strictify" / "strictify.ymm");
#endif
		for (const fs::path &w : where)
			if (found.empty() && fs::is_regular_file(w, ec)) found = w;
	}
	if (found.empty() || !fs::is_regular_file(found, ec)) {
		std::cerr << "ymm strictify: tools/strictify/strictify.ymm was not found (set YMM_STRICTIFY to it)\n";
		return 2;
	}
	std::vector<std::string> cmd;
	if (native) cmd = {found.string(), "--ymm", exe.string()};
	else cmd = {exe.string(), found.string(), "--", "--ymm", exe.string()};
	for (int i = 2; i < argc; i++) cmd.push_back(argv[i]);
	int rc = runArgv(cmd, false);
	if (rc == -1) std::cerr << "ymm strictify: cannot start " << cmd[0] << "\n";
	return rc < 0 ? 2 : rc;
}

// the core library next to ymm: shared on Linux/macOS, static on Windows (see CMakeLists.txt)
static const char *coreLibName() {
#if defined(_WIN32)
	return "libylang_core.a";
#elif defined(__APPLE__)
	return "libylang_core.dylib";
#else
	return "libylang_core.so";
#endif
}
static bool installedLayout(std::filesystem::path &inc, std::filesystem::path &lib) {
	namespace fs = std::filesystem;
	std::error_code ec;
	const fs::path dir = selfPath().parent_path();
	for (const fs::path &i : {dir / ".." / "include", dir / "include"})
		if (fs::exists(i / "ylang" / "transpiler_runtime.hpp", ec)) { inc = fs::weakly_canonical(i, ec); break; }
	for (const fs::path &l : {dir, dir / ".." / "lib"})
		if (fs::exists(l / coreLibName(), ec)) { lib = fs::weakly_canonical(l, ec); break; }
	return !inc.empty() && !lib.empty();
}
static bool sourceTreeUsable() {
	std::error_code ec;
	if (getenv("YMM_TEST_NO_SOURCE_TREE")) return false;
	return std::filesystem::exists(std::filesystem::path(YLANG_SOURCE_DIR) / "include" / "ylang" / "transpiler_runtime.hpp", ec) && std::filesystem::exists(std::filesystem::path(YLANG_BUILD_DIR) / "CMakeCache.txt", ec);
}

#ifdef _MSC_VER
void ymmInstallCrashTrace(); // src/crash_trace.cpp
#endif
int main(int argc, char *argv[]) {
	tuneAllocator();
#ifdef __linux__ // 500 nested native-to-VM calls are allowed (VM::run): 8.8 MB in a clang build, and the usual limit is 8 MB. The main stack grows on demand up to the soft limit
	if (struct rlimit rl; getrlimit(RLIMIT_STACK, &rl) == 0 && rl.rlim_cur < (rlim_t)32 << 20) {
		rl.rlim_cur = std::min<rlim_t>(rl.rlim_max, (rlim_t)32 << 20);
		setrlimit(RLIMIT_STACK, &rl);
	}
#endif
#ifdef _MSC_VER
	if (std::getenv("YMM_CRASH_TRACE")) ymmInstallCrashTrace();
#endif
	// global flags before a subcommand (`ymm --quiet strictify f.ymm`): the subcommand moves to the front and the flags follow it, so
	// `strictify` sees them (`--quiet`; an unknown one is its usage error) and `fix` sees `--dry-run`; `explain` has no use for flags
	std::vector<char *> reordered;
	{
		int k = 1;
		while (k < argc && argv[k][0] == '-' && argv[k][1]) k++;
		if (k > 1 && k < argc) {
			std::string w = argv[k];
			if (w == "strictify" || w == "explain" || w == "fix") {
				reordered.push_back(argv[0]);
				reordered.push_back(argv[k]);
				if (w != "explain")
					for (int i = 1; i < k; i++) reordered.push_back(argv[i]);
				for (int i = k + 1; i < argc; i++) reordered.push_back(argv[i]);
				reordered.push_back(nullptr);
				argc = (int)reordered.size() - 1;
				argv = reordered.data();
			}
		}
	}
	if (argc == 1) {
		runREPL();
		return 0;
	}
	if (std::string(argv[1]) == "explain")
	{
		int rc = explainCommand(argc > 2 ? argv[2] : "", std::cout, std::cerr);
		for (int i = 3; i < argc; i++) { // every code given, not only the first
			std::cout << "\n";
			rc |= explainCommand(argv[i], std::cout, std::cerr);
		}
		return rc;
	}
	if (std::string(argv[1]) == "strictify") return strictifyCommand(argc, argv);
	if (std::string(argv[1]) == "fix") {
		bool dry = false;
		std::string only;
		const char *file = nullptr;
		for (int i = 2; i < argc; i++) {
			std::string a = argv[i];
			if (a == "--dry-run") dry = true;
			else if (a == "--quiet") {} // fix prints only its result
			else if (a.compare(0, 7, "--only=") == 0) only = a.substr(7);
			else if (!file) file = argv[i];
			else {
				std::cerr << "FATAL ERROR: ymm fix takes one file, got '" << a << "' too\n";
				return 1;
			}
		}
		if (!file) {
			std::cerr << "usage: ymm fix [--dry-run] [--only=lint-kind] file.ymm\n";
			return 1;
		}
		return fixCommand(file, dry, only);
	}

	bool compileOnly = false;
	bool humanReadable = false;
	bool transpileToCpp = false;
	long workersAsked = 1; // --workers N: honoured by native builds; the VM runs tasks on one worker (docs/concurrency.md, "Concurrency 1.3")
	bool emitOnly = false; // --emit-cpp: write the C++ and stop
	bool staticApp = false; // --static: the core and the libraries are linked into the program
	bool releaseBuild = false; // --release (with -c / -t): fixed-width overflow wraps instead of raising
	int intOverflow = 0; // --int-overflow=bigint|raise|wrap (native strict code): what a plain `int` does when it leaves 64 bits
	bool dumpTypes = false; // --dump-types: print the static types of a strict file (undocumented, for tests)
	bool strictReport = std::getenv("YMM_STRICT_REPORT") != nullptr; // --strict-report: say on stderr whether a strict file took the native backend
	std::string emitPath;
	long flagDepth = 0; // --max-depth
	bool detOn = false, detRange = false; // --deterministic=SEED[..SEED2]
	unsigned long long detSeed = 0, detLast = 0;
	std::string taskFlagsStr; // --task-stack=.. --task-budget=.. --cleanup-grace=.. as written (baked into native programs that use tasks)
	std::vector<std::string> scriptArgs;
	int scriptAt = 0; // where the script path is in argv: what follows belongs to the script
	if (const char *q = std::getenv("YMM_QUIET")) g_quiet = *q && std::string(q) != "0";

	// flags only before the script path; everything after it belongs to the script
	for (int i = 1; i < argc; i++) {
		std::string arg = argv[i];
		if (scriptArgs.empty() && (arg == "--help" || (arg == "-h" && argc == 2))) {
			printUsage(std::cout);
			return 0;
		}
		if (scriptArgs.empty() && arg == "--dump-methods") { // undocumented: every built-in method name, one "kind name" per line (strict signature coverage)
			for (const std::string k : {"string", "list", "set", "tuple", "dict", "range", "int", "vector", "file", "bytes"})
				for (auto &nm : builtinMethodNames(k))
					std::cout << k << " " << nm << "\n";
			return 0;
		}
		if (scriptArgs.empty() && arg == "--version") {
			std::cout << VERSION_TEXT << "\n";
			return 0;
		}
		if (scriptArgs.empty() && (arg == "-c" || arg == "--compile")) {
			compileOnly = true;
		} else if (scriptArgs.empty() && (arg == "-h" || arg == "--humanreadable")) {
			humanReadable = true;
		} else if (scriptArgs.empty() && (arg == "-t" || arg == "--transpile")) {
			transpileToCpp = true;
		} else if (scriptArgs.empty() && (arg == "--quiet" || arg == "-q")) {
			g_quiet = true;
		} else if (scriptArgs.empty() && arg == "--release") {
			releaseBuild = true;
		} else if (scriptArgs.empty() && arg.compare(0, 15, "--int-overflow=") == 0) {
			std::string m = arg.substr(15);
			if (m == "bigint") intOverflow = 0;
			else if (m == "raise") intOverflow = 1;
			else if (m == "wrap") intOverflow = 2;
			else {
				std::cerr << "FATAL ERROR: --int-overflow needs bigint, raise or wrap\n";
				return 1;
			}
		} else if (scriptArgs.empty() && arg.compare(0, 16, "--deterministic=") == 0) { // --deterministic=SEED (a range SEED..SEED2 runs the program once per seed and reports the first that fails)
			std::string v = arg.substr(16);
			size_t dots = v.find("..");
			char *endp = nullptr;
			unsigned long long a = std::strtoull(v.c_str(), &endp, 10);
			if (v.empty() || (dots == std::string::npos && *endp != 0) || (dots != std::string::npos && endp != v.c_str() + dots)) {
				std::cerr << "FATAL ERROR: --deterministic needs a seed (--deterministic=7) or a range (--deterministic=0..100)\n";
				return 1;
			}
			detSeed = a;
			detLast = a;
			if (dots != std::string::npos) {
				detLast = std::strtoull(v.c_str() + dots + 2, &endp, 10);
				if (*endp != 0 || detLast < a) {
					std::cerr << "FATAL ERROR: --deterministic=A..B needs B >= A\n";
					return 1;
				}
				detRange = true;
			}
			detOn = true;
		} else if (scriptArgs.empty() && arg.compare(0, 13, "--task-stack=") == 0) {
			concSetTaskStack((size_t)std::strtoull(arg.c_str() + 13, nullptr, 10));
			taskFlagsStr += arg.substr(2) + " "; // `ymm -t` bakes the flags into a native program that uses tasks
		} else if (scriptArgs.empty() && arg.compare(0, 16, "--cleanup-grace=") == 0) {
			concSetCleanupGrace(std::strtod(arg.c_str() + 16, nullptr));
			taskFlagsStr += arg.substr(2) + " ";
		} else if (scriptArgs.empty() && (arg.compare(0, 10, "--workers=") == 0 || (arg == "--workers" && i + 1 < argc))) { // native tasks: worker threads (0 = hardware threads); the VM stays on one worker
			if (arg == "--workers") arg = "--workers=" + std::string(argv[++i]);
			workersAsked = std::strtol(arg.c_str() + 10, nullptr, 10);
			taskFlagsStr += arg.substr(2) + " ";
		} else if (scriptArgs.empty() && arg.compare(0, 14, "--task-budget=") == 0) {
			concSetTaskBudget(std::strtol(arg.c_str() + 14, nullptr, 10));
			taskFlagsStr += arg.substr(2) + " ";
		} else if (scriptArgs.empty() && arg == "--no-move") { // moves of a last use are an unobservable optimisation (design 10.3); the VM copies, so the flag changes nothing
		} else if (scriptArgs.empty() && arg == "--dump-types") {
			dumpTypes = true;
		} else if (scriptArgs.empty() && arg == "--max-depth") {
			char *endp = nullptr;
			long n = i + 1 < argc ? std::strtol(argv[i + 1], &endp, 10) : 0;
			if (i + 1 >= argc || *endp != 0 || n < 100 || n > 5000000) {
				std::cerr << "FATAL ERROR: --max-depth needs a whole number from 100 to 5000000\n";
				return 1;
			}
			flagDepth = n;
			i++;
		} else if (scriptArgs.empty() && (arg == "-D" || (arg.size() > 2 && arg.compare(0, 2, "-D") == 0))) { // -D NAME, -D NAME=value, -DNAME
			std::string def = arg.size() > 2 ? arg.substr(2) : (i + 1 < argc ? std::string(argv[++i]) : std::string());
			size_t eq = def.find('=');
			std::string dn = def.substr(0, eq);
			bool okName = !dn.empty() && (isalpha((unsigned char)dn[0]) || dn[0] == '_');
			for (char ch : dn)
				okName = okName && (isalnum((unsigned char)ch) || ch == '_');
			if (!okName) {
				std::cerr << "FATAL ERROR: -D needs NAME or NAME=value, got '" << def << "'\n";
				return 1;
			}
			lexDefines.push_back({dn, eq == std::string::npos ? std::string() : def.substr(eq + 1)});
		} else if (scriptArgs.empty() && arg == "--strict-report") {
			strictReport = true;
		} else if (scriptArgs.empty() && arg == "--emit-cpp") {
			transpileToCpp = emitOnly = true;
		} else if (arg == "--static" && (scriptArgs.empty() || transpileToCpp)) {
			staticApp = true;
		} else if (transpileToCpp && arg == "-o" && i + 1 < argc) { // may follow the file name
			emitPath = argv[++i];
		} else if (scriptArgs.empty() && arg.size() > 1 && arg[0] == '-') {
			std::cerr << "FATAL ERROR: unknown option '" << arg << "' (ymm --help lists the options)\n";
			return 1;
		} else {
			if (scriptArgs.empty()) scriptAt = i;
			scriptArgs.push_back(arg);
		}
	}
	g_stdNativeContainers = transpileToCpp;

	if (scriptArgs.empty()) {
		std::cerr << "FATAL ERROR: No input file provided.\n";
		std::cerr << "Usage: ymm [-c [-h] | -t] <file.ymm|file.ymc|file.yb> [args...], ymm fix <file.ymm>, ymm explain [code]   (ymm --help for more)\n";
		return 1;
	}
	if (staticApp && !transpileToCpp) {
		std::cerr << "FATAL ERROR: --static only applies together with -t (ymm -t --static file.ymm)\n";
		return 1;
	}
	if (humanReadable && !compileOnly) {
		std::cerr << "FATAL ERROR: -h only applies together with -c (ymm -c -h file.ymm writes file.yb)\n";
		return 1;
	}

	if (compileOnly && scriptArgs.size() > 1) {
		std::cerr << "FATAL ERROR: -c takes one file, got '" << scriptArgs[1] << "' too (the output goes to the current directory)\n";
		return 1;
	}

	if (detOn && detRange)
		return runSeedRange(argc, argv, scriptAt, detSeed, detLast);
	if (detOn)
		concSetDeterministic(detSeed);
	if (workersAsked != 1 && !transpileToCpp && !compileOnly && !g_quiet)
		std::cerr << "ymm: --workers=" << workersAsked << ": the VM runs tasks on one worker (native builds, `ymm -t`, use the workers); see docs/concurrency.md, Concurrency 1.3\n";
	std::string path = scriptArgs[0];
	std::filesystem::path p(path);
	std::string n = p.filename().string();
	std::string ext = p.extension().string();
	scriptArgs.insert(scriptArgs.begin() + 1, path);

	if (ext != ".ymm" && ext != ".ymc" && ext != ".yb") {
		std::cerr << "FATAL ERROR: " << (path.empty() ? "''" : path) << " must end with .ymm, .ymc, or .yb extension.\n";
		return 1;
	}
	if ((compileOnly || transpileToCpp) && ext != ".ymm") {
		std::cerr << "FATAL ERROR: " << (transpileToCpp ? "-t transpiles" : "-c compiles") << " .ymm source files; " << n << " is already compiled.\n";
		return 1;
	}

	{ // call depth limit: --max-depth, else ymm.json beside the program, else YMM_MAX_DEPTH, else 20000 (shortcut: the manifest is scanned for the key, not parsed)
		long depth = flagDepth;
		if (!depth) {
			std::ifstream mf((p.has_parent_path() ? p.parent_path() : std::filesystem::path(".")) / "ymm.json");
			std::string txt((std::istreambuf_iterator<char>(mf)), std::istreambuf_iterator<char>());
			size_t k = txt.find("\"max_call_depth\"");
			if (k != std::string::npos && (k = txt.find(':', k)) != std::string::npos)
				depth = std::atol(txt.c_str() + k + 1);
		}
		if (!depth && std::getenv("YMM_MAX_DEPTH"))
			depth = std::atol(std::getenv("YMM_MAX_DEPTH"));
		if (depth >= 100 && depth <= 5000000)
			g_maxCallDepth = depth;
		if (const char *e = std::getenv("YMM_TEST_DEPTH")) // tests (YMM_TEST_DEPTH=5 scripts/transpile_check.py --strict ...): a limit of a few calls, to compare what VM and native programs count as one
			g_maxCallDepth = std::max(2L, std::atol(e));
	}
	{ // ymm.json "defines": {"NAME": value, ...} (shortcut: scanned, not parsed; values are strings, numbers, true or false); -D flags win
		std::ifstream mf((p.has_parent_path() ? p.parent_path() : std::filesystem::path(".")) / "ymm.json");
		std::string txt((std::istreambuf_iterator<char>(mf)), std::istreambuf_iterator<char>());
		size_t k = txt.find("\"defines\"");
		if (k != std::string::npos && (k = txt.find('{', k)) != std::string::npos) {
			size_t end = txt.find('}', k);
			std::string body = txt.substr(k + 1, end == std::string::npos ? std::string::npos : end - k - 1);
			size_t q = 0;
			auto str = [&](std::string &out) {
				size_t a1 = body.find('"', q);
				if (a1 == std::string::npos) return false;
				size_t b1 = body.find('"', a1 + 1);
				if (b1 == std::string::npos) return false;
				out = body.substr(a1 + 1, b1 - a1 - 1);
				q = b1 + 1;
				return true;
			};
			std::string key;
			std::vector<std::pair<std::string, std::string>> fromJson;
			while (str(key)) {
				size_t c = body.find(':', q);
				if (c == std::string::npos) break;
				size_t v = body.find_first_not_of(" \t\r\n", c + 1);
				if (v == std::string::npos) break;
				std::string val;
				if (body[v] == '"') {
					q = c + 1;
					str(val);
				} else {
					size_t ve = body.find_first_of(",} \t\r\n", v);
					val = body.substr(v, ve == std::string::npos ? std::string::npos : ve - v);
					q = ve == std::string::npos ? body.size() : ve;
				}
				fromJson.push_back({key, val});
			}
			for (auto &d : fromJson) {
				bool given = false;
				for (auto &e : lexDefines) given = given || e.first == d.first;
				if (!given) lexDefines.push_back(d);
			}
		}
	}
	lexSourcePath = path;
	std::ifstream file(path, std::ios::binary);
	std::error_code isDirEc;
	if (!file || std::filesystem::is_directory(p, isDirEc)) {
		std::cerr << "FATAL ERROR: Cannot open file at path: " << path << "\n";
		return 1;
	}

	DEBUGGER_MODE_IS_ENABLED = false;
	enableColors();

	std::string code; // source text, for error context (empty for .ymc/.yb)
	// a compiled file has no name of its own in its line numbers: they belong to the source it came from
	if (ext == ".ymc" || ext == ".yb")
		n = p.stem().string() + ".ymm";
	diagSourceName = n;
	try {
		if (ext == ".ymc" || ext == ".yb") {
			std::unique_ptr<Chunk> chunk;
			CompiledSource from;
			try {
				std::stringstream whole; // in memory: the loader asks how many bytes are left at every count, a system call each time on a file
				whole << file.rdbuf();
				chunk.reset(ext == ".ymc" ? loadCompiled(whole, from) : loadAssembly(whole, &from));
				if (chunk)
					verifyChunk(chunk.get());
				g_fixedRelease = from.release; // a `--release` build: fixed-width arithmetic wraps
			} catch (const std::invalid_argument &) {
				std::cerr << "FATAL ERROR: cannot load " << p.filename().string() << ": corrupt or truncated file (a number is missing or malformed)\n";
				return 1;
			} catch (const std::out_of_range &) {
				std::cerr << "FATAL ERROR: cannot load " << p.filename().string() << ": corrupt file (a number is out of range)\n";
				return 1;
			} catch (const std::exception &e) {
				std::cerr << "FATAL ERROR: cannot load " << p.filename().string() << ": " << e.what() << "\n";
				return 1;
			}
			if (!chunk) {
				std::cerr << "FATAL ERROR: cannot load " << p.filename().string() << ": no code in file\n";
				return 1;
			}
			// quote source lines in errors while the .ymm it was compiled from is still there and unchanged
			if (!from.path.empty()) {
				std::ifstream srcFile(from.path, std::ios::binary);
				if (srcFile) {
					std::stringstream text;
					text << srcFile.rdbuf();
					if (text.str().size() == from.size && hashSource(text.str()) == from.hash) {
						code = text.str();
						n = std::filesystem::path(from.path).filename().string();
					}
				}
			}
			if (from.module)
				throw ModuleError("this file was compiled from a module ('#module'): it cannot be run as a program", 0, 0)
					.help("import the .ymm source from a program: `import \"" + n + "\"`");
			VM vm;
			Interpreter interp;
			setupVM(vm, interp);
			vm.moduleDir = std::filesystem::path(scriptArgs[0]).parent_path().string(); // D172: imports are looked up next to the program first
			runProgram(*chunk, vm, scriptArgs);
			return 0;
		}

		std::stringstream ss;
		ss << file.rdbuf();
		code = ss.str();
		diagSourceText = code;
		lexErrors.clear();
		PragmaInfo pragma = scanPragma(code); // `#mode=strict` at the head of the file; the line is blanked for the lexer
		auto tokens = tokenize(pragma.cleaned);
		const vector<Token> lexed = pragma.strict && transpileToCpp ? tokens : vector<Token>(); // for emitUnionCopies (the parser rewrites `extern` blocks in place)
		Parser parser(tokens);
		parser.checkFallOff = !pragma.strict;
		parser.strictFile = pragma.strict;
		parser.moduleFile = pragma.module;
		vector<Stmt *> program;
		ASTCleaner cleanup_guard{program};
		while (!parser.isAtEnd()) {
			if (Stmt *st = parser.parseStmtRecovering())
				program.push_back(st);
		}
		// every problem in the file at once: lexer and syntax errors, then (if it parsed) lints
		std::vector<Diagnostic> diags = pragmaDiagnostics(pragma.errors);
		for (const auto &e : lexErrors)
			diags.push_back(toDiagnostic(e, false));
		for (const auto &e : parser.errors)
			diags.push_back(toDiagnostic(e, false));
		if (diags.empty())
			for (auto &d : moduleDiagnostics(pragma, program, scriptArgs[0])) // `#module`: no main(), the name matches the file
				diags.push_back(std::move(d));
		bool parsed = diags.empty();
		Interpreter interp;
		if (parsed) {
			std::vector<std::string> known;
			for (auto &kv : interp.env->vars)
				known.push_back(kv.first);
			lintModuleFile = pragma.module;
			lintStrictFile = pragma.strict;
			for (auto &w : lintProgram(program, known))
				diags.push_back(std::move(w));
			addOldConstraintHints(diags, parser);
		}
		int moreErrors = parser.droppedErrors;
		auto report = [&](bool aborted) {
			for (auto &d : diags) // --release: every warning is an error; strict mode: a `@` capture the closure never changes
				if (d.severity == Severity::Warning && d.kind != "old-constraint" && (releaseBuild || (pragma.strict && d.kind == "unmutated-ref-capture"))) {
					d.severity = Severity::Error;
					d.notes.push_back(releaseBuild ? "this is an error because of --release (a warning is an error there)" : "this is an error because the file is in strict mode");
				}
			std::set<std::pair<int, int>> constErrors; // the strict checker's error says the same as the lint about the same place
			for (auto &d : diags)
				if (d.kind == "const-write")
					constErrors.insert({d.line, d.col});
			diags.erase(std::remove_if(diags.begin(), diags.end(), [&](const Diagnostic &d) { return d.kind == "const-reassignment" && constErrors.count({d.line, d.col}); }), diags.end());
			std::stable_sort(diags.begin(), diags.end(), [](const Diagnostic &a, const Diagnostic &b) {
				return a.line != b.line ? a.line < b.line : a.col < b.col;
			});
			int errs = 0, warns = 0;
			for (const auto &d : diags) {
				renderDiagnostic(std::cerr, d, code, n);
				(d.severity == Severity::Error ? errs : warns)++;
			}
			if (moreErrors > 0) {
				std::cerr << "... and " << moreErrors << " more syntax error" << (moreErrors == 1 ? "" : "s") << " not shown\n\n";
				errs += moreErrors;
				moreErrors = 0;
			}
			renderSummary(std::cerr, n, errs, warns, aborted);
			diags.clear();
			return errs;
		};
		if (!parsed) {
			report(true);
			return 1;
		}
		// the one strict-mode checker, before anything is compiled, so ymm, -c, -c -h, --emit-cpp and -t refuse the same files the same way
		if (pragma.strict) {
			StrictOptions sopts;
			sopts.file = scriptArgs[0];
			for (auto &kv : interp.env->vars)
				sopts.knownBuiltins.push_back(kv.first);
			sopts.moduleNames = [&interp](const std::string &lib) { // the members of a built-in module, loaded into a scratch environment
				std::vector<std::string> out;
				auto it = interp.modules.find(lib);
				if (!interp.builtinModule(lib)) return out;
				auto scratch = std::make_shared<Env>();
				try { it->second(scratch, std::vector<std::string>{"*"}); } catch (...) { return out; }
				for (auto &kv : scratch->vars) out.push_back(kv.first);
				return out;
			};
			std::string typeDump;
			if (dumpTypes) {
				sopts.dump = true;
				sopts.dumpOut = &typeDump;
			}
			capchk::desugarNestedCaptures(program, true); // nested `define function f<<...>>` becomes a local closure value
			std::vector<Diagnostic> strictWarnings;
			sopts.warnings = &strictWarnings;
			sopts.cycleWarn = transpileToCpp; // W0050 only for a native build
			auto strictErrors = strictCheckAll(program, sopts);
			for (auto &w : strictWarnings)
				diags.push_back(std::move(w)); // typed warnings (W0049): shown with the lints, never stop the run
			if (dumpTypes) {
				std::cout << typeDump;
				if (strictErrors.empty())
					return 0;
			}
			if (!strictErrors.empty()) {
				for (auto &d : strictErrors)
					diags.push_back(std::move(d));
				report(true);
				return 1;
			}
		}
		if (pragma.module && !compileOnly) { // a module is imported, never run or built as a program (-c checks and compiles it)
			LangError e = ModuleError(transpileToCpp ? "this file is a module ('#module'): it cannot be built as a program" : "this file is a module ('#module'): it cannot be run as a program",
											  pragma.moduleLine, pragma.moduleCol);
			e.help("import it from a program: `import \"" + std::filesystem::path(scriptArgs[0]).filename().string() + "\"`, then run or build that program");
			diags.push_back(toDiagnostic(e, false));
			report(true);
			return 1;
		}
#ifdef VM_DEBUG_MODE
		int mode;
		std::cout << "VM:1 DEBUG_VM:2 ";
		std::cin >> mode;
		DEBUGGER_MODE_IS_ENABLED = mode == 2;
#endif
		Chunk chunk;
		ByteCodeCompiler compiler(&chunk);
		// the transpiler resolves names like the VM, at run time, so only -c checks them statically
		if (compileOnly) {
			// compile-only mode checks names statically; declare top-level names so forward references resolve
			compiler.isCompileOnly = true;
			compiler.interp = &interp;
			for (Stmt *stmt : program) {
				if (!stmt)
					continue;
				if (stmt->type == StmtType::FUNC) {
					auto f = static_cast<FuncStmt *>(stmt);
					interp.env->set(f->name, Value::NoType(), false);
				} else if (stmt->type == StmtType::LET) {
					auto l = static_cast<LetStmt *>(stmt);
					interp.env->set(l->name, Value::NoType(), false);
				} else if (stmt->type == StmtType::MULTI_LET) {
					auto ml = static_cast<MultiLetStmt *>(stmt);
					for (const auto &name : ml->names) {
						interp.env->set(name, Value::NoType(), false);
					}
				} else if (stmt->type == StmtType::CLASS) {
					auto c = static_cast<ClassStmt *>(stmt);
					interp.env->set(c->name, Value::NoType(), false);
				}
			}
		}
		compiler.scanAssignments(program);
		// a compile error in one top-level statement does not hide errors in the others
		for (Stmt *stmt : program) {
			size_t localCount = compiler.locals.size();
			int depth = compiler.scopeDepth;
			try {
				compiler.compileStmt(stmt);
			} catch (const LangError &e) {
				diags.push_back(toDiagnostic(e, false));
				compiler.locals.erase(compiler.locals.begin() + localCount, compiler.locals.end());
				compiler.scopeDepth = depth;
				compiler.loopStack.clear();
				compiler.tryStack.clear();
			}
		}
		if (report(true) > 0)
			return 1;
		int line = program.empty() ? 0 : program.back()->line;
		int col = program.empty() ? 0 : program.back()->col;
		compiler.emitByte(OpCode::OP_NOTYPE, line, col);
		compiler.emitByte(OpCode::OP_RETURN, line, col);

		if (transpileToCpp) {
			// strict files whose every construct is inside the native subset skip the old backend (src/transpiler/strict_emit.cpp)
			std::string nativeCpp, nativeWhy;
			bool nativeStrict = false;
			std::vector<Stmt *> monoProgram; // generics (docs/generics.md): the program with one ordinary class / function per instance
			bool hasGenerics = false;
			if (pragma.strict) {
				if (const char *old = std::getenv("YMM_STRICT_OLD")) nativeWhy = std::string(old) == "failed" ? "the C++ compiler refused its code" : "forced to the old backend (YMM_STRICT_OLD)";
				else onBigStack([&] {
					gFxRelease = releaseBuild; gIntOverflow = intOverflow;
					for (Stmt *t : program)
						if (t && ((t->type == StmtType::CLASS && !static_cast<ClassStmt *>(t)->typeParams.empty()) || (t->type == StmtType::FUNC && !static_cast<FuncStmt *>(t)->typeParams.empty()))) hasGenerics = true;
						else if (t && t->type == StmtType::IMPORT && static_cast<ImportStmt *>(t)->libName.find(".ymm") != std::string::npos) hasGenerics = true; // also the namespace form (generics 4) // generics may come in from a module
						else if (t && t->type == StmtType::CLASS) // a method with type parameters of its own
							for (auto *body : {&static_cast<ClassStmt *>(t)->publicBody, &static_cast<ClassStmt *>(t)->privateBody, &static_cast<ClassStmt *>(t)->protectedBody})
								for (Stmt *m : *body)
									if (m && m->type == StmtType::FUNC && !static_cast<FuncStmt *>(m)->typeParams.empty()) hasGenerics = true;
					strictSetTaskFlags(taskFlagsStr + (detOn ? "deterministic=" + std::to_string(detSeed) : std::string()), [&] { auto isId = [](char c) { return std::isalnum((unsigned char)c) || c == '_'; }; for (size_t at = code.find("spawn"); at != std::string::npos; at = code.find("spawn", at + 1)) if ((at == 0 || !isId(code[at - 1])) && (at + 5 >= code.size() || !isId(code[at + 5]))) return true; return false; }()); // the word `spawn` (a name like spawn_tile is not it)
					if (emitUnionCopies(lexed, interp, scriptArgs[0], p.stem().string(), nativeCpp)) {
						nativeStrict = true;
						return;
					}
					if (hasGenerics) {
						StrictOptions mo;
						mo.file = scriptArgs[0];
						for (auto &kv : interp.env->vars) mo.knownBuiltins.push_back(kv.first);
						mo.mono = true;
						mo.monoOut = &monoProgram;
						strictTypeCheck(program, mo);
					}
					nativeStrict = strictEmitCpp(hasGenerics ? monoProgram : program, p.stem().string(), nativeCpp, nativeWhy);
				});
				if (nativeStrict && !gOneWorkerWhy.empty())
					std::cerr << "note: the tasks of this program run on one worker, because " << gOneWorkerWhy << " (`let const` numbers and strings, Atomic, Mutex, RwLock and Channel can be used on all workers)\n";
				if (strictReport) { std::cerr << "strict-native: " << (nativeStrict ? "yes" : "no: " + nativeWhy) << "\n"; if (!nativeStrict) for (size_t b = 0, e; (e = gAlsoRefused.find('\n', b)) != std::string::npos; b = e + 1) std::cerr << "strict-native: also refused: " << gAlsoRefused.substr(b, e - b) << "\n"; }
			}
#if YLANG_WITH_OLD_BACKEND
			CppTranspiler transpiler(&chunk);
			transpiler.isBuiltinModule = [&interp](const std::string &lib) { return interp.builtinModule(lib); };
			for (const char *prop : {".line", ".col"}) // does the program read an error's position?
				for (size_t at = code.find(prop); at != std::string::npos; at = code.find(prop, at + 1)) {
					size_t after = at + strlen(prop);
					if (after >= code.size() || !(std::isalnum((unsigned char)code[after]) || code[after] == '_'))
						transpiler.posTracking = true;
				}
			if (std::getenv("YMM_TP_POS"))
				transpiler.posTracking = true; // forced on: used to check that the wrappers compile everywhere
			bool strictOnce = false; // a strict program the strict backend refuses: its reason is reported once, at its own position
			auto strictRefusal = [&](int fallLine, int fallCol) {
				if (strictOnce) return;
				strictOnce = true;
				std::string why = nativeWhy;
				int ln = fallLine, cl = fallCol;
				size_t at = why.rfind(" at ");
				if (at != std::string::npos) {
					int a1 = 0, a2 = 0;
					if (std::sscanf(why.c_str() + at, " at %d:%d", &a1, &a2) == 2) {
						ln = a1; cl = a2;
						size_t fp = why.find("(file ", at);
						std::string where; // the place that is refused can be in another file than the program's own: name it
						if (fp != std::string::npos && why.find(')', fp) != std::string::npos) where = " in " + why.substr(fp + 6, why.find(')', fp) - fp - 6) + ":" + std::to_string(a1) + ":" + std::to_string(a2);
						why.erase(at);
						why += where;
					}
				}
				std::string more;
				for (size_t b = 0, e; (e = gAlsoRefused.find('\n', b)) != std::string::npos; b = e + 1) more += "\n  also refused: " + gAlsoRefused.substr(b, e - b);
				transpiler.unsupportedAt("this strict program (the strict native backend refuses it: " + why + ")" + more + "\n  run it with `ymm " + path + "`", ln, cl);
			};
			// N1 (D196): a refusal whose reason is "the VM shares" names a program where the old backend copies what the VM shares: its build would print other output, so `-t` stops here
			if (!nativeStrict && pragma.strict && (nativeWhy.find("assigned a list that something else holds") != std::string::npos || nativeWhy.find("`:=` of a vector variable") != std::string::npos || nativeWhy.find("handed out by a method") != std::string::npos || nativeWhy.find("the VM returns the receiver itself") != std::string::npos || nativeWhy.find("the stored value follows later changes") != std::string::npos)) strictRefusal(0, 0);
			// N5 (D202): the strict backend refused this program, and the old backend copies where the VM shares: a program with such a route is not built (found by scripts/strict_fuzz.py --share)
			if (!nativeStrict && pragma.strict) {
				std::string shWhat;
				int shL = 0, shC = 0;
				if (strictVmShares(hasGenerics ? monoProgram : program, shWhat, shL, shC)) {
					std::string why = nativeWhy;
					size_t at = why.rfind(" at ");
					if (at != std::string::npos && at + 4 < why.size() && std::isdigit((unsigned char)why[at + 4])) {
						size_t fp = why.find("(file ", at);
						std::string where = fp != std::string::npos && why.find(')', fp) != std::string::npos ? " in " + why.substr(fp + 6, why.find(')', fp) - fp - 6) + ":" + why.substr(at + 4, fp - at - 5) : std::string(); // (file:line:col of the refusal)
						why.erase(at);
						why += where;
					}
					transpiler.unsupportedAt("this strict program: " + shWhat + ". The strict native backend refuses the program (" + why + ") and the old backend that would build it copies what the VM shares, so its output would differ; run it with `ymm " + path + "`", shL, shC);
				}
			}
			if (!nativeStrict) { // the concurrency 1.1 API (RwLock, Task.each/map/fold, Thread.start) is native for strict files the strict backend takes; anything else is VM-only: a native build would miscompile it, so it is refused with a reason
				std::vector<Token> ctoks = tokenize(code);
				for (size_t i = 0; i + 1 < ctoks.size(); i++) {
					const Token &t = ctoks[i], &next = ctoks[i + 1];
					if (t.type != TokenType::IDENTIFIER)
						continue;
					bool gen = t.value == "RwLock" && next.type == TokenType::LBRACKET;
					bool userCls = false; // a program's own class named Task or Thread is not the built-in
					if ((t.value == "Task" || t.value == "Thread") && next.type == TokenType::DOT)
						for (size_t k = 0; k + 2 < ctoks.size() && !userCls; k++)
							userCls = ctoks[k].type == TokenType::CLASS && ctoks[k + 1].type == TokenType::IDENTIFIER && ctoks[k + 1].value == t.value;
					if ((t.value == "Task" || t.value == "Thread") && next.type == TokenType::DOT && !userCls)
						gen = true; // Task.each / Task.map / Task.fold, Thread.start
					if (gen) {
						if (pragma.strict) { strictRefusal(t.line, t.col); break; }
						transpiler.unsupportedAt("concurrency (`" + t.value + "`: RwLock, Task.each/map/fold, Thread.start) is VM-only for a file that is not `#mode=strict`; line " + std::to_string(t.line) + " is the first construct that blocks a native build; run `ymm strictify "  + path + "` to get a strict copy that builds natively, or run the program with `ymm "  + path + "`", t.line, t.col);
					}
				}
			}
			if (!nativeStrict) { // concurrency (spawn, select, Channel, Mutex, Atomic): the strict native backend compiles it on Linux and macOS (docs/concurrency.md, "Native tasks"); everything else is VM-only: a native build would miscompile it, so it is refused with a reason
				std::vector<Token> ctoks = tokenize(code);
				for (size_t i = 0; i + 1 < ctoks.size(); i++) {
					const Token &t = ctoks[i], &next = ctoks[i + 1];
					if (t.type != TokenType::IDENTIFIER)
						continue;
					bool sp = t.value == "spawn" && next.line == t.line && (next.type == TokenType::BITWISE_SHL || next.type == TokenType::IDENTIFIER);
					bool sel = t.value == "select" && next.type == TokenType::COLON && i + 2 < ctoks.size() && ctoks[i + 2].type == TokenType::LBRACE;
					bool gen = (t.value == "Channel" || t.value == "Atomic" || t.value == "Mutex") && next.type == TokenType::LBRACKET;
					if (sp || sel || gen) {
						if (pragma.strict) { strictRefusal(t.line, t.col); break; }
						transpiler.unsupportedAt("concurrency (`" + t.value + "`: spawn, select, Task, Channel, Mutex, Atomic) is VM-only for a file that is not `#mode=strict` (a strict file compiles it natively); line " + std::to_string(t.line) + " is the first construct that blocks a native build; run `ymm strictify "  + path + "` to get a strict copy that builds natively, or run the program with `ymm "  + path + "`", t.line, t.col);
					}
				}
			}
			if (!nativeStrict) { // fixed-width numbers (int8 .. float64, `255u8`): the strict native backend takes them (docs/strict-mode-log-fixed.md); the old backend and a strict program the strict backend refuses stop here with a reason
				std::vector<Token> toks = tokenize(code);
				for (size_t i = 0; i < toks.size(); i++) {
					const Token &t = toks[i];
					bool ctor = t.type == TokenType::IDENTIFIER && fwFromName(t.value) != FW_NONE && (t.value != "byte" || (i + 1 < toks.size() && toks[i + 1].type == TokenType::LPAREN));
					if ((ctor || (t.type == TokenType::NUMBER && Parser::hasFwSuffix(t.value))) && pragma.strict) strictRefusal(t.line, t.col);
					else if (ctor || (t.type == TokenType::NUMBER && Parser::hasFwSuffix(t.value)))
						transpiler.unsupportedAt("fixed-width numbers (`" + t.value + "`: " + (pragma.strict ? "the strict native backend refuses this program (" + nativeWhy + "); the old backend has no int8 .. float64" : "the old native backend has no int8 .. float64; a `#mode=strict` file can use them natively") + ")", t.line, t.col);
				}
			}
			if (!nativeStrict && pragma.strict) { // a matrix (D191, `stack_array[stack_array[..]..]`): the old backend would keep the rows as shared lists, the VM and the strict backend copy them
				std::vector<Token> toks = tokenize(code);
				for (size_t i = 0; i + 2 < toks.size(); i++)
					if (toks[i].type == TokenType::IDENTIFIER && toks[i].value == "stack_array" && toks[i + 1].type == TokenType::LBRACKET && toks[i + 2].type == TokenType::IDENTIFIER && toks[i + 2].value == "stack_array")
						strictRefusal(toks[i].line, toks[i].col);
					else if (toks[i].type == TokenType::IDENTIFIER && (toks[i].value == "bitset" || toks[i].value == "ordered_map") && toks[i + 1].type == TokenType::LBRACKET && !(i > 0 && toks[i - 1].type == TokenType::DOT))
						strictRefusal(toks[i].line, toks[i].col); // `-t` leaves out the classes that the VM runs these on (g_stdNativeContainers): the program would end with a NameError
			}
			if (!nativeStrict) { // the packed `bytes` type (and the read_bytes that returns one): the old native backend has no object for it; the strict native backend takes it for reads (docs/bytes-type.md)
				std::vector<Token> toks = tokenize(code);
				for (size_t i = 0; i < toks.size(); i++) {
					const Token &t = toks[i];
					bool use = i + 1 < toks.size() && toks[i + 1].type == TokenType::LPAREN && !(i > 0 && (toks[i - 1].type == TokenType::DOT || toks[i - 1].type == TokenType::FUNCTION)); // `bytes(...)` (a `.bytes(` call or a method defined as `function bytes(` is not the type); a type written `: bytes` / `-> bytes` too
					bool typed = i > 0 && (toks[i - 1].type == TokenType::COLON || toks[i - 1].type == TokenType::ARROW);
					if (t.type == TokenType::IDENTIFIER && ((t.value == "bytes" && (use || typed)) || (t.value == "read_bytes" && !(i > 0 && (toks[i - 1].type == TokenType::DOT || toks[i - 1].type == TokenType::FUNCTION)))))
						{ if (pragma.strict) { strictRefusal(t.line, t.col); continue; } }
					if (t.type == TokenType::IDENTIFIER && ((t.value == "bytes" && (use || typed)) || (t.value == "read_bytes" && !(i > 0 && (toks[i - 1].type == TokenType::DOT || toks[i - 1].type == TokenType::FUNCTION)))))
						transpiler.unsupportedAt("`" + t.value + "` (the old native backend has no packed bytes type" + (pragma.strict ? "; the strict native backend refuses this program (" + nativeWhy + ")" : "; a `#mode=strict` file can use it natively when it only reads it") + ")", t.line, t.col);
				}
			}
			if (!nativeStrict) { // __copy__ / __ref__ run at every plain / @ binding (arguments, loop variables, stores) in the VM; the old native backend does not yet (ruling 3 of 2026-12-14)
				std::vector<Token> toks = tokenize(code);
				for (const Token &t : toks)
					if (t.type == TokenType::IDENTIFIER && (t.value == "__copy__" || t.value == "__ref__")) { // one error: every later mention (the definition, `x.__copy__()`, `__ref__`) has the same cause
						transpiler.unsupportedAt("`" + t.value + "` (the native backends do not run the binding hooks at every argument, loop variable and store yet)", t.line, t.col);
						break;
					}
			}
			// D189: the strict pass above rewrote `program` in place to the instance names (`Rows_list_int`) whose classes only exist in monoProgram: the old backend takes that one
			std::vector<Stmt *> &oldProgram = hasGenerics && !monoProgram.empty() ? monoProgram : program;
			if (!nativeStrict) onBigStack([&] {
				transpiler.prePass(oldProgram);
				for (Stmt *stmt : oldProgram)
					transpiler.transpileStmt(stmt);
			});
			if (!nativeStrict && !transpiler.unsupported.empty()) {
				// nothing is written or built: a program that would fail at run time is refused now
				for (const auto &u : transpiler.unsupported) {
					Diagnostic d;
					d.kind = "unsupported";
					d.title = "`ymm -t` cannot transpile " + u.what;
					d.line = u.line;
					d.col = u.col;
					d.helps.push_back("run it with `ymm " + n + "` (the VM supports every construct), or remove this construct");
					renderDiagnostic(std::cerr, d, code, n);
				}
				std::cerr << "error: could not transpile " << n << " (" << transpiler.unsupported.size() << (transpiler.unsupported.size() == 1 ? " unsupported construct)\n" : " unsupported constructs)\n");
				return 1;
			}
			if (staticApp && !nativeStrict && transpiler.fileImport) { // such a program loads the module from its source file when it runs: no program for another machine
				Diagnostic d;
				d.kind = "unsupported";
				d.title = "`ymm -t --static` cannot link the module '" + transpiler.fileImport->libName + "' into the program: " + (pragma.strict ? "the strict native backend refuses this program (" + nativeWhy + "), and the old one loads modules from their source files at run time" : "only the strict native backend compiles modules, and this file is not `#mode=strict`");
				d.line = transpiler.fileImport->line;
				d.col = transpiler.fileImport->col;
				d.helps.push_back("make the program and its modules `#mode=strict`, or build without --static for this machine only");
				renderDiagnostic(std::cerr, d, code, n);
				return 1;
			}
			if (!nativeStrict && pragma.strict && !emitOnly && !strictReport && !g_quiet && !std::getenv("YMM_STRICT_OLD")) { // the fallback is slower: say so, and why
				std::string why = nativeWhy, where = n;
				const size_t at = why.rfind(" at ");
				int ln = 0, cl = 0;
				if (at != std::string::npos && std::sscanf(why.c_str() + at, " at %d:%d", &ln, &cl) == 2) {
					const size_t fl = why.find("(file ", at);
					if (fl != std::string::npos) { // the refusal is in a module: its file (the first of two when a line has nodes in both)
						std::string f = why.substr(fl + 6, why.find_first_of(" )", fl + 6) - (fl + 6));
						if (!f.empty()) where = f;
					}
					why.erase(at);
					where += ":" + std::to_string(ln) + ":" + std::to_string(cl);
				}
				std::cerr << "note: " << where << ": the strict native backend does not take this program (" << why << "); it is built with the older, slower backend\n";
			}
#else
			if (!nativeStrict) {
				std::cerr << "error: " << ylang::leftOutFeature("old-backend") << (pragma.strict ? " (the strict native backend refuses this program: " + nativeWhy + ")" : "; add `#mode=strict` to the file") << "\n";
				return 1;
			}
#endif
			std::string cppOut;
			if (nativeStrict) cppOut = nativeCpp;
#if YLANG_WITH_OLD_BACKEND
			else onBigStack([&] { cppOut = transpiler.finalize(p.stem().string()); });
#endif
			if (emitOnly) {
				std::ofstream out(emitPath.empty() ? (p.parent_path() / (p.stem().string() + ".cpp")).string() : emitPath, std::ios::binary);
				out << cppOut << std::flush;
				if (!out) {
					std::cerr << "FATAL ERROR: cannot write the C++ output file\n";
					return 1;
				}
				return 0;
			}
			std::filesystem::path outBinPath = emitPath.empty() ? p.parent_path() / p.stem() : std::filesystem::path(emitPath);
			std::filesystem::path outCpp = emitPath.empty() ? p.parent_path() / (p.stem().string() + ".cpp") : std::filesystem::path(emitPath + ".cpp");
#ifdef _WIN32
			if (!outBinPath.has_extension()) outBinPath += ".exe"; // Windows runs only *.exe: `ymm -t prog.ymm` makes prog.exe
#endif
			if (std::filesystem::is_directory(outBinPath)) {
				std::cerr << "FATAL ERROR: cannot write the executable " << outBinPath.string() << ": a directory has that name\n";
				return 1;
			}
			std::cout << "Writing " << outCpp.string() << " and executable " << outBinPath.string() << " (files with these names are replaced)\n";
			{
				std::ofstream cppFile(outCpp, std::ios::binary); // kept for the user to read
				cppFile << cppOut;
				cppFile.flush();
				if (!cppFile) {
					std::cerr << "FATAL ERROR: cannot write " << outCpp.string() << " (is the directory read-only? use -o <path> to write elsewhere)\n";
					return 1;
				}
			}
			// The C++ of the strict backend did not compile: the older backend builds the program then, in a second ymm
			auto failed = [&](const std::string &see) {
				std::cerr << "C++ compilation of the transpiled code failed (" << see << ")\n";
#if YLANG_WITH_OLD_BACKEND
				if (nativeStrict && !std::getenv("YMM_NO_FALLBACK")) {
					std::cerr << "note: the older, slower backend builds the program now. If that works, the failure is a fault of ymm: please report the program\n";
#ifdef _WIN32
					_putenv_s("YMM_STRICT_OLD", "failed");
#else
					setenv("YMM_STRICT_OLD", "failed", 1);
#endif
					std::vector<std::string> again(argv, argv + argc);
					again[0] = selfPath().string();
					return runArgv(again, false);
				}
#endif
				return 1;
			};
			if (staticApp) {
#ifdef _WIN32
				std::cerr << "error: `ymm -t --static` is not available on Windows yet (a program made with `ymm -t` has the core linked in there; only imported libraries stay separate files)\n";
				return 1;
#endif
				if (!sourceTreeUsable() || !std::filesystem::exists(std::filesystem::path(YLANG_SOURCE_DIR) / "cmake" / "static_app.cmake")) {
					std::cerr << "error: `ymm -t --static` compiles the language core as well and needs the source tree ymm was built from (yenv keeps it in ~/.yenv/toolchain)\n";
					return 1;
				}
				std::cout.flush();
				const std::filesystem::path src = YLANG_SOURCE_DIR;
				std::vector<std::string> cmd = {cmakeProgram(), "-DAPP_CPP=" + std::filesystem::absolute(outCpp).string(), "-DAPP_OUT=" + std::filesystem::absolute(outBinPath).string(), "-DYLANG_DIR=" + src.string(),
					"-DYENV_DIR=" + yenvDir(), "-DCACHE=" + std::string(YLANG_BUILD_DIR) + "/static", "-P", (src / "cmake" / "static_app.cmake").string()};
				if (runArgv(cmd, false) != 0) return failed("see the messages above");
				std::cout << "Successfully built native executable: " << outBinPath.string() << "\n";
				return 0;
			}
			std::filesystem::path instInc, instLib;
			if (installedLayout(instInc, instLib)) {
				// no source tree needed: the installed headers and library, the compiler found by CXX or `c++`
				const char *cxx = getenv("CXX");
				std::cout << "Successfully transpiled C++ code to " << outCpp.string() << "\nCompiling with " << (cxx ? cxx : "c++") << " (linking y-- core from " << instLib.string() << ")...\n";
				std::vector<std::string> cmd = {cxx ? cxx : "c++", "-std=c++17", "-O3", "-w", "-fPIE", "-ffp-contract=off", "-DYLANG_NO_HEAVY_INCLUDES", "-I" + (instInc / "ylang").string(), "-I" + instInc.string(),
					outCpp.string(), "-o", outBinPath.string(), "-pthread"};
				// GCC stops inlining once a program has grown by 40 %: small functions of hot loops then stay calls (15 apps: 9 % fewer cycles with these two, up to 23 %). clang ignores them
				for (const char *f : {"--param=early-inlining-insns=60", "--param=inline-unit-growth=100"}) cmd.push_back(f);
				cmd.push_back("-fno-stack-protector"); // some distributions switch it on for every program; the checks of the language leave it nothing to find (glimmer: 3 % of the cycles)
#ifdef YS_WIN_FIBERS
				cmd.push_back("-DYS_WIN_FIBERS"); // the same task backend as this ymm (include/ylang/task_platform.hpp)
#endif
#if defined(__linux__)
				for (const char *f : {"-no-pie", "-rdynamic"}) cmd.push_back(f);
				int st = 0;
				if (outBinPath.string().find('\n') == std::string::npos && runArgvCapture({cmd[0], "--version"}, st).find("clang") == std::string::npos) cmd.push_back("-flto=auto"); // GCC compiles the parts of a big program side by side (through a makefile, which cannot name a file with a line break)
#endif
#if !defined(_WIN32)
				cmd.push_back("-Wl,-rpath," + instLib.string());
#else
				cmd.push_back("-Wl,--stack,268435456"); // the runtime's stack guard assumes this size
#endif
				cmd.push_back((instLib / coreLibName()).string());
				cmd.push_back("-lm");
#if defined(__linux__)
				cmd.push_back("-ldl");
				cmd.push_back("-lrt");
#endif
				if (runArgv(cmd, true) != 0) return failed("run this to see the errors: " + joinArgs(cmd));
				std::cout << "Successfully built native executable: " << outBinPath.string() << "\n";
				return 0;
			}
			if (!sourceTreeUsable()) {
				std::cerr << "error: `ymm -t` needs the y-- headers and the y-- core library (libylang_core) next to the executable (<exe dir>/../include/ylang and <exe dir> or <exe dir>/../lib; `cmake --install` puts them there) or the source tree ymm was built from\n";
				return 1;
			}
			// the cached transpiled_bin target always builds this one file, so runs take a lock: write, build and copy happen under it
			// shortcut: paths are baked in at build time, so this mode needs ymm's source/build tree to still exist
			const std::filesystem::path runDir = YLANG_RUNTIME_DIR, buildDir = YLANG_BUILD_DIR; // where CMake puts ymm and transpiled_bin
			std::filesystem::create_directories(runDir);
#ifndef _WIN32
			int lockFd = open((runDir / "transpiled.lock").c_str(), O_CREAT | O_RDWR, 0644);
			if (lockFd >= 0) flock(lockFd, LOCK_EX); // released when the process exits
#else
			// no flock here: a file opened for this process alone (share mode 0), let go when the process exits
			const std::filesystem::path lockFile = runDir / "transpiled.lock";
			HANDLE lock;
			while ((lock = CreateFileW(lockFile.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)) == INVALID_HANDLE_VALUE) {
				if (GetLastError() != ERROR_SHARING_VIOLATION) {
					std::cerr << "error: cannot write " << lockFile.string() << "\n";
					return 1;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
			}
#endif
			std::ofstream(runDir / "transpiled.cpp", std::ios::binary) << cppOut;
			std::cout << "Successfully transpiled C++ code to " << outCpp.string() << "\n";
			std::cout << "Compiling with CMake (linking y-- core)...\n";
			std::vector<std::string> cmd = {cmakeProgram(), "--build", buildDir.string(), "--target", "transpiled_bin", "--config", "Release"}; // --config: a Visual Studio project builds Debug by default; ignored by the others
			if (runArgv(cmd, true) != 0) {
#ifndef _WIN32
				if (lockFd >= 0) close(lockFd); // (the second ymm takes it)
#else
				CloseHandle(lock);
#endif
				return failed("run `" + joinArgs(cmd) + "` to see errors");
			}
			std::error_code copyEc;
			std::filesystem::copy_file(runDir / "transpiled_bin" EXE_SUFFIX, outBinPath, std::filesystem::copy_options::overwrite_existing, copyEc);
			if (copyEc) {
				std::cerr << "FATAL ERROR: cannot write the executable " << outBinPath.string() << ": " << copyEc.message() << "\n";
				return 1;
			}
			std::cout << "Successfully built native executable: " << outBinPath.string() << "\n";
			return 0;
		}
		if (compileOnly) {
			std::string outPath = p.stem().string() + (humanReadable ? ".yb" : ".ymc");
			// serialize fully before touching the file so a failure leaves no half-written output
			std::ostringstream buf(humanReadable ? std::ios::out : std::ios::out | std::ios::binary);
			CompiledSource from;
			from.path = std::filesystem::absolute(p).string();
			from.size = code.size();
			from.hash = hashSource(code);
			from.release = releaseBuild;
			from.strict = pragma.strict; // checked now; running the compiled file does not check again
			from.module = pragma.module; // a compiled module is still a module: ymm refuses to run it
			if (humanReadable)
				saveAssembly(&chunk, buf, &from);
			else
				saveCompiled(&chunk, buf, from);
			std::ofstream outFile(outPath, humanReadable ? std::ios::out : std::ios::binary);
			outFile << buf.str() << std::flush;
			if (!outFile) {
				std::cerr << "FATAL ERROR: cannot write " << outPath << "\n";
				return 1;
			}
			std::cout << "Successfully compiled to " << outPath << "\n";
			return 0;
		}
		VM vm;
		setupVM(vm, interp);
		vm.moduleDir = std::filesystem::path(scriptArgs[0]).parent_path().string(); // D172: imports are looked up next to the program first
		runProgram(chunk, vm, scriptArgs);
	} catch (const LangError &e) {
		std::cout.flush(); // the program's own output first, then the error
		renderDiagnostic(std::cerr, toDiagnostic(e, true), code, n);
		std::cerr << "Program crashed: error code " << e.code << ", process exit status 1\n";
		return 1; // e.code doesn't fit an 8-bit process exit status
	} catch (const std::bad_alloc &) {
		std::terminate(); // its handler prints the MemoryError (tuneAllocator)
	} catch (const std::exception &e) {
		std::cerr << "Internal C++ Error: " << e.what() << "\n";
		return 1;
	}
	return 0;
}
void runREPL() {
	std::cout << "y-- 1.0.0 Interactive Shell\n";
	std::cout << "Type 'exit' to quit.\n";
	std::cout << "Type 'ts' to toggle output suppression.\n";
	std::cout << "Type 'clear' to clear the screen.\n";
	VM vm;
	vm.printOutput = true;
	Interpreter interp;
	vm.globals = interp.env;
	vm.methodResolver = [&](MethodCallExpr *m) { return interp.Resolve_methods(m); };
	vm.importResolver = [&](std::string libName, std::vector<std::string> symbols, std::shared_ptr<Env> targetEnv) {
		interp.resolveImport(libName, symbols, targetEnv);
	};
	replxx::Replxx rx;
	rx.install_window_change_handler();
	rx.set_highlighter_callback(ymm_highlighter);
	std::string codeBuffer;
	int openBraces = 0;
	int openParens = 0;
	int openBrackets = 0;
#ifndef _WIN32
	if (fcntl(0, F_GETFD) == -1) {
		std::cerr << "ymm: no standard input, so the interactive shell cannot start (pass a file to run: ymm program.ymm)\n";
		return;
	}
#endif
	int deadReads = 0;
	while (true) {
		std::string prompt = codeBuffer.empty() ? "\033[38;2;100;180;255m>>>\033[38;2;0m " : "\033[38;2;100;180;255m...\033[38;2;0m ";
		errno = 0;
		char const *c_line = rx.input(prompt);
		if (!c_line) {
			if (!codeBuffer.empty())
				std::cerr << "unexpected end of input: the statement was not finished and was not run\n";
			break;
		}
		std::string line(c_line);
		// input that can never arrive (closed or unreadable stdin, a background job): stop instead of prompting forever
		if (line.empty() && (errno == EBADF || errno == EIO) && ++deadReads > 3)
			break;
		if (!line.empty())
			deadReads = 0;
		if (codeBuffer.empty()) {
			if (line == "exit" || line == "quit") {
				std::cout << "Exiting the interactive shell...\n";
				break;
			}
			if (line == "ts") {
				vm.printOutput = !vm.printOutput;
				std::cout << (vm.printOutput ? "output suppression disabled" : "output suppression enabled") << "\n";
				rx.history_add(line);
				continue;
			}
			if (line == "clear") {
				rx.clear_screen();
				rx.history_add(line);
				continue;
			}
			if (line.empty())
				continue;
		}
		if (!line.empty()) {
			rx.history_add(line);
		}
		codeBuffer += line + "\n";
		openBraces = openParens = openBrackets = 0;
		try { // counted in the tokens: a bracket inside a string or a comment opens nothing
			lexErrors.clear();
			for (const Token &t : tokenize(codeBuffer)) {
				if (t.type == TokenType::LBRACE) openBraces++;
				if (t.type == TokenType::RBRACE) openBraces--;
				if (t.type == TokenType::LPAREN) openParens++;
				if (t.type == TokenType::RPAREN) openParens--;
				if (t.type == TokenType::LBRACKET) openBrackets++;
				if (t.type == TokenType::RBRACKET) openBrackets--;
			}
		} catch (const std::exception &) {
		} // reported below
		if (openBraces > 0 || openParens > 0 || openBrackets > 0) {
			continue;
		}
		try {
			lexErrors.clear();
			auto tokens = tokenize(codeBuffer);
			Parser parser(tokens);
			parser.isReplMode = true;
			vector<Stmt *> program;
			ASTCleaner cleanup_guard{program};
			while (!parser.isAtEnd()) {
				if (Stmt *st = parser.parseStmtRecovering())
					program.push_back(st);
			}
			std::vector<LangError> syntax = lexErrors;
			syntax.insert(syntax.end(), parser.errors.begin(), parser.errors.end());
			if (!syntax.empty()) {
				// `x +` or `x = `: the input just stops early, so wait for the rest (an empty line gives up)
				bool atEnd = !line.empty();
				size_t lastLen = line.find_last_not_of(" \t\r");
				lastLen = lastLen == std::string::npos ? 0 : lastLen + 1;
				int lines = (int)std::count(codeBuffer.begin(), codeBuffer.end(), '\n');
				for (const auto &e : syntax) // the error sits after the last character typed
					atEnd = atEnd && ((e.line == lines && (size_t)e.col > lastLen) || e.message.find("end of file") != std::string::npos);
				if (atEnd)
					continue;
				for (const auto &e : syntax)
					renderDiagnostic(std::cerr, toDiagnostic(e, false), codeBuffer, "<input>");
				codeBuffer = "";
				continue;
			}
			Chunk chunk;
			ByteCodeCompiler compiler(&chunk);
			compiler.isReplMode = true;
			for (Stmt *stmt : program) {
				compiler.compileStmt(stmt);
			}
			compiler.emitByte(OpCode::OP_NOTYPE, 0, 0);
			compiler.emitByte(OpCode::OP_RETURN, 0, 0);
			vm.run(chunk);
			vm.stack.clear();
			vm.frames.clear();
		} catch (const LangError &e) {
			renderDiagnostic(std::cerr, toDiagnostic(e, true), codeBuffer, "<input>");
			vm.stack.clear();
			vm.frames.clear();
		} catch (const std::exception &e) {
			std::cerr << "Internal C++ Error: " << e.what() << "\n";
			vm.stack.clear();
			vm.frames.clear();
		}
		codeBuffer = "";
	}
}
void ymm_highlighter(std::string const &input, replxx::Replxx::colors_t &colors) {
	try {
		auto tokens = tokenize(input);
		size_t charIndex = 0;
		for (const auto &token : tokens) {
			replxx::Replxx::Color c = replxx::Replxx::Color::DEFAULT;
			switch (token.type) {
			case TokenType::LET:
			case TokenType::DEFINE:
			case TokenType::FUNCTION:
			case TokenType::RETURN:
			case TokenType::IF:
			case TokenType::ELSE_IF:
			case TokenType::ELSE:
			case TokenType::FOR:
			case TokenType::WHILE:
			case TokenType::DO:
			case TokenType::THEN:
			case TokenType::BREAK:
			case TokenType::CONTINUE:
			case TokenType::SKIP:
			case TokenType::DELETE:
			case TokenType::CONST:
			case TokenType::ASSERT:
			case TokenType::SWITCH:
			case TokenType::CASE:
			case TokenType::DEFAULT:
			case TokenType::TRY:
			case TokenType::THROW:
			case TokenType::CATCH:
			case TokenType::FINALLY:
			case TokenType::IMPORT:
			case TokenType::FROM:
			case TokenType::LAMBDA:
			case TokenType::OMIT:
			case TokenType::CLASS:
			case TokenType::INHERITS:
			case TokenType::PUBLIC:
			case TokenType::PRIVATE:
			case TokenType::PROTECTED:
			case TokenType::CACHED:
			case TokenType::AND:
			case TokenType::OR:
			case TokenType::NOT:
			case TokenType::XOR:
			case TokenType::NAND:
			case TokenType::NOR:
			case TokenType::NXOR:
			case TokenType::IS:
			case TokenType::IN:
			case TokenType::IS_IN:
			case TokenType::IS_NOT:
			case TokenType::IS_NOT_IN:
				c = replxx::Replxx::Color::MAGENTA;
				break;
			case TokenType::TRUE:
			case TokenType::FALSE:
			case TokenType::NUMBER:
				c = replxx::Replxx::Color::YELLOW;
				break;
			case TokenType::STRING:
			case TokenType::FSTRING:
				c = replxx::Replxx::Color::GREEN;
				break;
			case TokenType::ASSIGN:
			case TokenType::PLUS:
			case TokenType::MINUS:
			case TokenType::STAR:
			case TokenType::SLASH:
			case TokenType::PLUS_EQ:
			case TokenType::MINUS_EQ:
			case TokenType::STAR_EQ:
			case TokenType::DIV_EQ:
			case TokenType::FLOOR_DIV:
			case TokenType::FLOOR_DIV_EQ:
			case TokenType::MOD:
			case TokenType::MOD_EQ:
			case TokenType::POW:
			case TokenType::POW_EQ:
			case TokenType::INCREMENT:
			case TokenType::DECREMENT:
			case TokenType::ARROW:
			case TokenType::EQ:
			case TokenType::STRICT_EQ:
			case TokenType::NEQ:
			case TokenType::STRICT_NEQ:
			case TokenType::GT:
			case TokenType::LT:
			case TokenType::GTE:
			case TokenType::LTE:
			case TokenType::AND_EQ:
			case TokenType::OR_EQ:
			case TokenType::XOR_EQ:
			case TokenType::COLON_EQ:
				c = replxx::Replxx::Color::CYAN;
				break;
			case TokenType::IDENTIFIER: {
				const string &lex = token.value;
				if (lex == "int" || lex == "float" || lex == "string" || lex == "bool" || lex == "list" || lex == "set" || lex == "dict" || lex == "tuple" || lex == "vector" || lex == "range" || lex == "bytes") {
					c = replxx::Replxx::Color::CYAN;
				} else if (!lex.empty() && std::isupper(lex[0])) {
					c = replxx::Replxx::Color::YELLOW;
				}
				break;
			}
			default:
				c = replxx::Replxx::Color::DEFAULT;
				break;
			}
			size_t pos = input.find(token.value, charIndex);
			if (pos != std::string::npos) {
				charIndex = pos;
				for (size_t i = 0; i < token.value.length(); i++) {
					if (charIndex < colors.size()) {
						colors[charIndex] = c;
					}
					charIndex++;
				}
			}
		}
	} catch (...) {
	}
}