#pragma once
#ifndef YLANG_ERRORS_HPP
#define YLANG_ERRORS_HPP
#include <exception>
#include <memory>
#include <string>
#include <vector>
using std::string;
struct HeapObject;

// one call on the stack when an error escaped: innermost first
struct TraceEntry {
	string function; // "" for top-level code
	int line, col;
	string file; // "" for the main program, else the module file the call is in
};

// a machine-applicable edit: on `line`, the first `oldText` at or after `col` becomes `newText` (`ymm fix` applies it)
struct Fix {
	int line = 0, col = 0;
	string oldText, newText;
	string what; // "compare values with `===`"
};

struct LangError : public std::exception {
	string type;
	string message;
	long long code;
	int line;
	int col;
	string fullMessage;
	string file; // module file the error happened in ("" for the main program)
	// diagnostics: how many columns the caret underlines, a label under it, and extra lines
	int length = 1;
	string label;
	string kindDoc; // replaces the built-in type's usual description in the crash note
	std::vector<string> notes; // "= note: ..."
	std::vector<string> helps; // "= help: ..."
	std::vector<Fix> fixes;
	// a user-defined error (an instance of a class inheriting Error): the instance and its class chain
	std::shared_ptr<HeapObject> payload;
	std::vector<string> lineage;
	std::vector<TraceEntry> trace;
	bool rethrown = false; // thrown again after a catch/finally: line/col are where it first happened
	LangError(string t, string m, long long c, int l, int col_)
		 : type(t), message(m), code(c), line(l), col(col_) {
		fullMessage = type + " [Line " + std::to_string(line) + ":" +
						  std::to_string(col) + "]: " + message;
	}
	const char *what() const noexcept override { return fullMessage.c_str(); }
	LangError &help(const string &h) {
		helps.push_back(h);
		return *this;
	}
	LangError &fix(int l, int c, const string &oldText, const string &newText, const string &what) {
		fixes.push_back({l, c, oldText, newText, what});
		return *this;
	}
	LangError &note(const string &n) {
		notes.push_back(n);
		return *this;
	}
};

// root of every error; its user-visible name is "Error"
struct BaseError : LangError {
	BaseError(string m, int l, int c) : LangError("Error", m, -1000000, l, c) {}
};

// X(Name, Parent, code, description): the whole built-in hierarchy. Every entry is a C++ exception type
// and, at run time, a class of the same name that programs can throw, catch and inherit from.
#define YLANG_ERROR_TYPES(X)                                                                          \
	X(InternalError, BaseError, -1100000, "a bug inside ymm itself")                                  \
	X(ControlFlowError, BaseError, -1200000, "break/continue/return used where it cannot apply")      \
	X(ReturnSignal, ControlFlowError, -1200100, "internal: carries a return value")                   \
	X(BreakSignal, ControlFlowError, -1200200, "internal: carries a break")                           \
	X(ContinueSignal, ControlFlowError, -1200300, "internal: carries a continue")                     \
	X(ParseError, BaseError, -2000000, "the source text could not be read as a program")              \
	X(SyntaxError, ParseError, -2000100, "the program breaks a grammar rule")                         \
	X(IndentationError, ParseError, -2000200, "inconsistent indentation")                             \
	X(UnexpectedTokenError, ParseError, -2000300, "a token appeared where it cannot")                 \
	X(UnterminatedLiteralError, ParseError, -2000400, "a string or comment was never closed")         \
	X(RuntimeError, BaseError, -3000000, "something went wrong while the program ran")                \
	X(NameError, RuntimeError, -3010000, "a name is not defined")                                     \
	X(UnboundLocalError, NameError, -3010100, "a local was read before it was given a value")         \
	X(AttributeError, RuntimeError, -3020000, "an object has no such field or method")                \
	X(AccessError, AttributeError, -3020100, "a private or protected member was used from outside")   \
	X(TypeError, RuntimeError, -3030000, "a value has the wrong type for the operation")              \
	X(NotCallableError, TypeError, -3030100, "a value that is not a function was called")             \
	X(ArgumentError, RuntimeError, -3040000, "a function was called with the wrong arguments")        \
	X(MissingArgumentError, ArgumentError, -3040100, "a required argument was not passed")            \
	X(TooManyArgumentsError, ArgumentError, -3040200, "more arguments than parameters were passed")   \
	X(UnknownArgumentError, ArgumentError, -3040300, "a keyword argument names no parameter")         \
	X(ValueError, RuntimeError, -3050000, "a value has the right type but an invalid content")        \
	X(EmptyContainerError, ValueError, -3050100, "an operation needs a non-empty container")          \
	X(FormatError, ValueError, -3050200, "a format string or format spec is malformed")              \
	X(EncodingError, ValueError, -3050300, "text could not be encoded or decoded")                    \
	X(ConstError, RuntimeError, -3060000, "a const value was changed")                                \
	X(MutationError, ConstError, -3060100, "a container was changed while it could not be")           \
	X(OwnershipError, RuntimeError, -3070000, "a value was used after its owner gave it up")          \
	X(LookupError, RuntimeError, -3075000, "a key or index does not exist")                           \
	X(IndexError, LookupError, -3080000, "an index is out of range")                                  \
	X(KeyError, LookupError, -3090000, "a key is not in the dictionary")                              \
	X(RangeError, RuntimeError, -3100000, "a number is outside the allowed range")                    \
	X(AssertionError, RuntimeError, -3110000, "an assert failed")                                     \
	X(RecursionError, RuntimeError, -3120000, "the call stack grew too deep")                         \
	X(ReferenceError, RuntimeError, -3130000, "a reference cannot be used")                           \
	X(NullReferenceError, ReferenceError, -3130100, "a null reference was dereferenced")              \
	X(NotImplementedError, RuntimeError, -3140000, "a feature or method is not implemented")          \
	X(InvalidStateError, RuntimeError, -3150000, "an object is not in a state that allows the call")  \
	X(ImportError, RuntimeError, -3200000, "a module could not be imported")                          \
	X(ModuleNotFoundError, ImportError, -3200100, "no module with that name or path exists")          \
	X(CircularImportError, ImportError, -3200200, "modules import each other in a cycle")             \
	X(InvalidImportError, ImportError, -3200300, "an import statement names something that is not there") \
	X(IOError, RuntimeError, -3300000, "reading or writing outside the program failed")               \
	X(FileNotFoundError, IOError, -3300100, "a file does not exist")                                  \
	X(PermissionError, IOError, -3300200, "the program may not access a file")                        \
	X(EOFError, IOError, -3300300, "input ended early")                                               \
	X(FileClosedError, IOError, -3300400, "a closed file was used")                                   \
	X(MathError, RuntimeError, -3400000, "an arithmetic operation failed")                            \
	X(DivisionByZeroError, MathError, -3400100, "a number was divided by zero")                       \
	X(OverflowError, MathError, -3400200, "a result is too large to represent")                       \
	X(UnderflowError, MathError, -3400300, "a result is too small to represent")                      \
	X(DomainError, MathError, -3400400, "a math function got an argument outside its domain")         \
	X(CastError, RuntimeError, -3500000, "a value cannot be converted to the requested type")         \
	X(IteratorError, RuntimeError, -3510000, "iteration failed or ended")                             \
	X(TimeoutError, RuntimeError, -3520000, "an operation took too long")                             \
	X(MemoryError, RuntimeError, -3600000, "memory ran out")                                          \
	X(SystemError, RuntimeError, -3700000, "the operating system reported a failure")                 \
	X(OSError, SystemError, -3700100, "an operating system call failed")                              \
	X(EnvironmentError, SystemError, -3700200, "an environment variable is missing or invalid")       \
	X(SignalError, SystemError, -3700300, "the process received a signal")                            \
	X(Warning, BaseError, -7000000, "not an error: something looks wrong")                            \
	X(DeprecationWarning, Warning, -7010000, "a feature is going away")                               \
	X(RuntimeWarning, Warning, -7020000, "suspicious behaviour at run time")                          \
	X(ImportWarning, Warning, -7030000, "suspicious import") \
	X(ClosedError, RuntimeError, -3530000, "a channel was closed")                                    \
	X(TransferError, RuntimeError, -3540000, "a value cannot cross a task boundary")                  \
	X(DeadlockError, RuntimeError, -3550000, "no task can ever run again")                            \
	X(TaskFailedError, RuntimeError, -3560000, "a task failed and its error could not cross, or a strict file joined a cancelled task that has a result")         \
	X(AggregateError, RuntimeError, -3570000, "several tasks failed at one scope exit")               \
	X(CancelledError, BaseError, -3580000, "the task was cancelled (not an Error: `catch Error` never sees it)") \
	X(FFIError, SystemError, -3710000, "a foreign function could not be declared, loaded or called")   \
	X(DeadlineError, CancelledError, -3590000, "a task was cancelled by its own `cancel_after` deadline")      \
	X(ModuleError, ImportError, -3200400, "a `#module` file was run as a program, or a `#private:` name of a module was used") \
	X(SocketError, IOError, -3300500, "a socket call failed (`e.code` is the system's errno, `e.message` its text)") \
	X(ThreadAffinityError, FFIError, -3710100, "a foreign function opened in one `Thread.start` thread was called from another")

#define YLANG_DEFINE_ERROR(Name, Parent, Code, Doc)                     \
	struct Name : Parent {                                              \
		Name(string m, int l, int c) : Parent(m, l, c) {                \
			type = #Name;                                                 \
			code = Code;                                                  \
		}                                                                 \
	};
YLANG_ERROR_TYPES(YLANG_DEFINE_ERROR)
#undef YLANG_DEFINE_ERROR

struct ErrorTypeInfo {
	const char *name;
	const char *parent; // "" for Error itself
	long long code;
	const char *doc;
};
// Error first, then every built-in error, parents before children
const std::vector<ErrorTypeInfo> &builtinErrorTypes();
const ErrorTypeInfo *findErrorType(const string &name);
// the y-- name for an error type other languages call `name` (ZeroDivisionError -> DivisionByZeroError), or ""
string foreignErrorName(const string &name);
// a Warning, one of its children, or a user class inheriting Warning
bool isWarningError(const LangError &e);
// a LangError of the named built-in type (or Error when the name is unknown)
LangError makeError(const string &type, const string &message, int line, int col);

#endif // YLANG_ERRORS_HPP
