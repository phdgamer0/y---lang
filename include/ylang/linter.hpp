#pragma once
#ifndef YLANG_LINTER_HPP
#define YLANG_LINTER_HPP
#include "ast.hpp"
#include "diagnostics.hpp"

// warnings about code that runs but is probably wrong; knownNames are names defined outside the program
// (built-in functions and classes)
std::vector<Diagnostic> lintProgram(const std::vector<Stmt *> &program, const std::vector<string> &knownNames);

#endif
