#include "ylang/errors.hpp"
#include <unordered_map>

const std::vector<ErrorTypeInfo> &builtinErrorTypes() {
	static const std::vector<ErrorTypeInfo> table = [] {
		std::vector<ErrorTypeInfo> t{{"Error", "", -1000000, "the root of every error"}};
#define YLANG_ERROR_ROW(Name, Parent, Code, Doc) \
	t.push_back({#Name, string(#Parent) == "BaseError" ? "Error" : #Parent, Code, Doc});
		YLANG_ERROR_TYPES(YLANG_ERROR_ROW)
#undef YLANG_ERROR_ROW
		return t;
	}();
	return table;
}

const ErrorTypeInfo *findErrorType(const string &name) {
	static const std::unordered_map<string, const ErrorTypeInfo *> byName = [] {
		std::unordered_map<string, const ErrorTypeInfo *> m;
		for (const auto &e : builtinErrorTypes())
			m[e.name] = &e;
		return m;
	}();
	auto it = byName.find(name);
	return it == byName.end() ? nullptr : it->second;
}

string foreignErrorName(const string &name) {
	static const std::unordered_map<string, string> foreign = {
		{"ZeroDivisionError", "DivisionByZeroError"}, {"Exception", "Error"}, {"BaseException", "Error"},
		{"ArithmeticError", "MathError"}, {"StopIteration", "IteratorError"}, {"KeyboardInterrupt", "SignalError"},
		{"NullPointerException", "NullReferenceError"}, {"IllegalArgumentException", "ArgumentError"},
		{"IllegalStateException", "InvalidStateError"}, {"UnsupportedOperationException", "NotImplementedError"},
		{"ConnectionError", "IOError"}, {"FileExistsError", "IOError"}, {"ModuleNotFound", "ModuleNotFoundError"}};
	auto it = foreign.find(name);
	return it == foreign.end() ? "" : it->second;
}

LangError makeError(const string &type, const string &message, int line, int col) {
	const ErrorTypeInfo *info = findErrorType(type);
	return LangError(info ? type : "Error", message, info ? info->code : -1000000, line, col);
}

bool errorTypeMatches(const std::string &errType, const std::string &catchType);
bool isWarningError(const LangError &e) {
	if (errorTypeMatches(e.type, "Warning") && e.type != "Error")
		return true;
	for (const auto &n : e.lineage)
		if (n == "Warning")
			return true;
	return false;
}

bool errorTypeMatches(const std::string &errType, const std::string &catchType) {
	if (catchType == "Error") // CancelledError is not an Error (concurrency design 10.7): only `catch CancelledError` takes it
		return !errorTypeMatches(errType, "CancelledError");
	for (const ErrorTypeInfo *e = findErrorType(errType); e; e = findErrorType(e->parent))
		if (catchType == e->name)
			return true;
	return errType == catchType;
}
