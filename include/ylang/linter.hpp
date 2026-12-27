#pragma once
#ifndef YLANG_LINTER_HPP
#define YLANG_LINTER_HPP
#include "ast.hpp"
#include "diagnostics.hpp"

// warnings about code that runs but is probably wrong; knownNames are names defined outside the program
// (built-in functions and classes)
inline bool lintStrictFile = false; // the file being linted starts with #mode=strict (lints that need exact static types)
inline bool lintModuleFile = false; // the file being linted is a `#module`: it has no main() to miss
std::vector<Diagnostic> lintProgram(const std::vector<Stmt *> &program, const std::vector<string> &knownNames);

#endif
