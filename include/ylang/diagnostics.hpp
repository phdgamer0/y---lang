#pragma once
#ifndef YLANG_DIAGNOSTICS_HPP
#define YLANG_DIAGNOSTICS_HPP
#include "errors.hpp"
#include <ostream>
#include <string>
#include <vector>

enum class Severity { Error,
	Warning };

// one message for the user: an error that stops the program, or a lint warning
struct Diagnostic {
	Severity severity = Severity::Error;
	string kind;  // shown in brackets: error[SyntaxError], warning[unused-variable]
	string title; // the one-line message
	int line = 0, col = 0;
	string label; // printed after the underline
	string focus; // underline this word (the first one at or after col) instead of the token at col
	std::vector<string> notes, helps;
	std::vector<Fix> fixes; // shown as "= suggestion", applied by `ymm fix`
	std::vector<TraceEntry> trace; // runtime errors: the calls the error passed through, innermost first
	long long code = 0;				 // runtime errors: the error code
	std::vector<string> lineage;	 // user-defined errors: their class chain
	string kindDoc; // replaces the built-in type's description in the note
	bool runtime = false;
	string file; // module file the error is in ("" for the main program)
	bool rethrown = false; // trace[0] is where it was rethrown, not where it happened
};

// source text of an imported module, so errors inside it quote the right file
void registerModuleSource(const string &file, const string &source);
Diagnostic toDiagnostic(const LangError &e, bool runtime);
// the file the program came from, so a Warning raised while it runs can be shown with its source line
extern string diagSourceName, diagSourceText;
// prints one diagnostic; source may be empty (compiled .ymc/.yb files have no text to quote)
void renderDiagnostic(std::ostream &out, const Diagnostic &d, const string &source, const string &fileName);
// "error: could not compile x.ymm (3 errors, 1 warning)"
void renderSummary(std::ostream &out, const string &fileName, int errors, int warnings, bool aborted);

// applies one fix to the text of its line; false when oldText is not there (the line changed)
bool applyFix(string &lineText, const Fix &f);

// the candidate closest to name (by edit distance), or "" when none is close enough to be a likely typo
string closestMatch(const string &name, const std::vector<string> &candidates);

#endif
