#pragma once
#ifndef YLANG_EXPLAIN_HPP
#define YLANG_EXPLAIN_HPP
#include <ostream>
#include <string>
#include <vector>

struct LintInfo {
	const char *name;
	const char *summary;
};
// every lint, in code order: lintTable()[0] is W0001. Append only, so codes never change.
const std::vector<LintInfo> &lintTable();

// "E0012" for an error type, "W0007" for a lint, "" for anything else (user-defined error classes)
std::string diagnosticCode(const std::string &kind);
// the error type or lint a code, a numeric error code or a name stands for; "" when unknown
std::string kindOfCode(const std::string &what);
// the long explanation of one error type or lint (explain_text.cpp); nullptr when none is written
const char *explainText(const std::string &kind);
// `ymm explain <code|name>`; with an empty `what` lists every code. Returns the process exit status.
int explainCommand(const std::string &what, std::ostream &out, std::ostream &err);

#endif
