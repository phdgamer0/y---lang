#include "ylang/explain.hpp"
#include "ylang/diagnostics.hpp"
#include "ylang/strict_check.hpp"
#include <cstdio>

const std::vector<LintInfo> &lintTable() {
	// append only: the position of a lint is its W code
	static const std::vector<LintInfo> table = {
		{"unused-variable", "a variable is declared but never read"},
		{"undefined-name", "a name is used that nothing defines"},
		{"shadowed-builtin", "a declaration hides a built-in function or class"},
		{"redeclared-variable", "a second `let` for the same name in one scope"},
		{"self-comparison", "a variable is compared with itself"},
		{"self-assignment", "a variable, field or element is assigned to itself"},
		{"use-before-definition", "a top-level initialiser calls a function defined further down"},
		{"unreachable-code", "code after return, throw, break or continue"},
		{"constant-condition", "a condition that is always true or always false"},
		{"switch-without-exit", "a switch body that neither leaves the switch nor changes its value"},
		{"duplicate-definition", "one function or class defined twice"},
		{"missing-main", "the program has no main() function"},
		{"unknown-error-type", "a catch names something that is not an error type"},
		{"unreachable-catch", "a catch that an earlier catch already covers"},
		{"empty-catch", "a catch with an empty body hides errors"},
		{"useless-expression", "an expression statement with no effect"},
		{"duplicate-case", "two cases of one switch have the same value"},
		{"truthiness-comparison", "`==` or `!=` against a literal compares truthiness, not values"},
		{"bitwise-on-conditions", "`&&` or `||` (bitwise) used between conditions"},
		{"chained-comparison", "`a < b < c` compares the result of `a < b` with c"},
		{"float-comparison", "exact equality against a float literal"},
		{"inplace-result", "the result of an in-place method is stored, but the receiver changed too"},
		{"unused-result", "the value of a call that only computes a value is thrown away"},
		{"unused-parameter", "a function parameter is never read"},
		{"unused-import", "an imported module or name is never used"},
		{"shadowed-variable", "a `let` in an inner block hides a variable of an outer block"},
		{"empty-block", "an if, loop or function with an empty body"},
		{"duplicate-condition", "the same condition appears twice in one if/elif chain"},
		{"duplicate-key", "a dict or set literal lists the same key twice"},
		{"division-by-zero", "division or modulo by a literal zero"},
		{"redundant-bool-comparison", "comparing with `true` or `false` adds nothing"},
		{"constant-assert", "an assert whose condition is a literal that is always true"},
		{"inconsistent-return", "some returns give a value and some do not"},
		{"return-in-finally", "a return inside finally swallows any pending error"},
		{"infinite-loop", "a `while true` loop that nothing can leave"},
		{"argument-count", "a call passes a number of arguments no definition accepts"},
		{"useless-fstring", "an f-string without any `{...}` field"},
		{"missing-super-call", "a constructor of a subclass never calls super()"},
		{"const-reassignment", "a `let const` name is assigned again"},
		{"loop-variable-reassigned", "the loop variable of a for-each is overwritten in the body"},
		{"identical-branches", "both branches of a ternary are the same expression"},
		{"negative-step-range", "a literal range whose bounds make it empty"},
		{"nested-function-clash", "a nested function has the name of a global function"},
		{"never-changed", "a variable, parameter, loop variable or `as` binding that is only read could be const"},
		{"removed-file-name", "a PascalCase FileStream name (Open, SafeOpen, Read, Write, ...) that was renamed to snake_case"},
		{"unmutated-ref-capture", "a `<<@a>>` capture that the closure never changes: write `<<@const a>>`"},
		{"ffi-raw-pointer", "a call of an extern function that takes or returns a raw `ptr` (or is variadic) outside a class method"},
		{"dropped-mutation", "a list, set or dict parameter that the function only changes: the caller's collection stays as it was (the parameter is a copy)"},
		{"copied-task-items", "the list, set or dict given to Task.each / map / fold holds lists or objects and is not a `let const`: it is deeply copied for the tasks (strict mode)"},
		{"reference-cycle", "a class whose objects can reach themselves through strong fields: a native program (`ymm -t`) has no cycle collector and frees such objects only when it ends (make the back reference `weak`, or mark a field `acyclic`)"},
		{"bare-named-argument", "a call of your own function written `f(a = 1)`: a named argument is written `f(%a = 1)`"},
		{"float-int-lookup", "a list[float] or set[float] searched for an int (`fs.contains(1)`, `1 is in fs`): `1 === 1.0` is false, so it never matches (strict files)"},
		{"hidden-overload", "a subclass defines a method that has several overloads in its parent: the overloads it does not redefine are hidden"},
		{"old-constraint", "a `#constraint Name = ...` line: `define type Name = ...` is the current spelling (a hint, `ymm fix` rewrites it)"},
	};
	return table;
}

static std::string numbered(char letter, size_t n) {
	char buf[16];
	std::snprintf(buf, sizeof buf, "%c%04zu", letter, n);
	return buf;
}

std::string diagnosticCode(const std::string &kind) {
	const auto &errors = builtinErrorTypes();
	for (size_t i = 0; i < errors.size(); i++)
		if (kind == errors[i].name)
			return numbered('E', i + 1);
	const auto &lints = lintTable();
	for (size_t i = 0; i < lints.size(); i++)
		if (kind == lints[i].name)
			return numbered('W', i + 1);
	const auto &strict = strictTable();
	for (size_t i = 0; i < strict.size(); i++)
		if (kind == strict[i].name)
			return numbered('S', i + 1);
	return "";
}

std::string kindOfCode(const std::string &what) {
	if (what.empty())
		return "";
	for (const auto &e : builtinErrorTypes())
		if (what == e.name || what == std::to_string(e.code) || "-" + what == std::to_string(e.code) || diagnosticCode(e.name) == what)
			return e.name;
	for (const auto &l : lintTable())
		if (what == l.name || diagnosticCode(l.name) == what)
			return l.name;
	for (const auto &l : strictTable())
		if (what == l.name || diagnosticCode(l.name) == what)
			return l.name;
	// e12, E12, w7, s3: the short spellings
	if (what.size() > 1 && std::string("EeWwSs").find(what[0]) != std::string::npos && what.find_first_not_of("0123456789", 1) == std::string::npos) {
		size_t n = std::stoul(what.substr(1).substr(0, 9));
		bool isError = what[0] == 'E' || what[0] == 'e';
		if ((what[0] == 'S' || what[0] == 's') && n >= 1 && n <= strictTable().size())
			return strictTable()[n - 1].name;
		if (what[0] == 'S' || what[0] == 's')
			return "";
		if (isError && n >= 1 && n <= builtinErrorTypes().size())
			return builtinErrorTypes()[n - 1].name;
		if (!isError && n >= 1 && n <= lintTable().size())
			return lintTable()[n - 1].name;
	}
	return "";
}

int explainCommand(const std::string &what, std::ostream &out, std::ostream &err) {
	if (what.empty()) {
		out << "Errors:\n";
		for (const auto &e : builtinErrorTypes())
			out << "  " << diagnosticCode(e.name) << "  " << e.name << ": " << e.doc << "\n";
		out << "\nWarnings (lints):\n";
		for (const auto &l : lintTable())
			out << "  " << diagnosticCode(l.name) << "  " << l.name << ": " << l.summary << "\n";
		out << "\nStrict-mode errors (`#mode=strict`):\n";
		for (const auto &l : strictTable())
			out << "  " << diagnosticCode(l.name) << "  " << l.name << ": " << l.summary << "\n";
		out << "\nRun `ymm explain <code or name>` for the full explanation of one of them.\n";
		return 0;
	}
	std::string kind = kindOfCode(what);
	if (kind.empty()) {
		std::vector<std::string> names;
		for (const auto &e : builtinErrorTypes())
			names.push_back(e.name);
		for (const auto &l : lintTable())
			names.push_back(l.name);
		for (const auto &l : strictTable())
			names.push_back(l.name);
		std::string guess = closestMatch(what, names);
		err << "ymm explain: '" << what << "' is not an error code, an error type or a lint";
		if (!guess.empty())
			err << " (did you mean '" << guess << "'?)";
		err << "\nRun `ymm explain` to list them all.\n";
		return 1;
	}
	const ErrorTypeInfo *info = findErrorType(kind);
	out << diagnosticCode(kind) << ": " << kind << "\n";
	if (info) {
		out << "Error type, numeric code " << info->code;
		std::string chain;
		for (const ErrorTypeInfo *p = findErrorType(info->parent); p; p = findErrorType(p->parent))
			chain += std::string(chain.empty() ? "" : " -> ") + p->name;
		if (!chain.empty())
			out << ", inherits " << chain;
		out << "\nIn short: " << info->doc << ".\n";
	} else {
		for (const auto &l : lintTable())
			if (kind == l.name)
				out << "Warning (lint)\nIn short: " << l.summary << ".\n";
		for (const auto &l : strictTable())
			if (kind == l.name)
				out << "Strict-mode error (the file starts with #mode=strict)\nIn short: " << l.summary << ".\n";
	}
	if (const char *text = explainText(kind))
		out << "\n" << text << (std::string(text).empty() || std::string(text).back() == '\n' ? "" : "\n");
	return 0;
}
