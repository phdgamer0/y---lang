#pragma once
#ifndef YLANG_STRICT_CHECK_HPP
#define YLANG_STRICT_CHECK_HPP
#include "ast.hpp"
#include "diagnostics.hpp"
#include "explain.hpp"
#include "lexer.hpp"
#include "strict_types.hpp"

// `#mode=strict` (stage S1, docs/strict-mode-design.md): the syntactic checks over a parsed file. They need no
// expression types and never change what an accepted program means: a program that passes runs exactly as it does
// without the pragma. Every error of the file is returned (sorted by position); an empty result means "accepted".
// Used by every path that takes a strict file: ymm file, -c, -c -h, --emit-cpp, -t, ymm fix and a `import "x.ymm"`.
std::vector<Diagnostic> strictCheck(const std::vector<Stmt *> &program);

// the syntactic checks above plus the static type checker (stage S2, strict_types.hpp): every error of the file, sorted
// union parameters of plain values, native pass only (src/strict_union_copies.cpp): turns the eligible functions of a freshly parsed program into generics
struct UnionCopied { std::string name; int firstLine, lastLine; };
std::vector<UnionCopied> markUnionCopies(const std::vector<Stmt *> &program, const std::vector<Token> &tokens, const std::set<std::string> &skip);
std::set<std::string> unionCopiesToDrop(const std::vector<Diagnostic> &errors, const std::vector<UnionCopied> &done);
std::vector<Diagnostic> strictCheckAll(const std::vector<Stmt *> &program, const StrictOptions &opts);

// pragma problems (unknown mode, mode twice) as diagnostics, like the checks
std::vector<Diagnostic> pragmaDiagnostics(const std::vector<LangError> &errors);

// `#module` files: a main() in one, a `#module name` that is not the file name (file: the path of the file, for its name)
std::vector<Diagnostic> moduleDiagnostics(const PragmaInfo &pragma, const std::vector<Stmt *> &program, const std::string &file);

// the first diagnostic as an error to throw (an import of a strict module that fails its checks); the others are named in a note
LangError strictToError(const std::vector<Diagnostic> &diags);

// the strict-mode error codes S0001...: lintTable() style, append only
const std::vector<LintInfo> &strictTable();

#endif // YLANG_STRICT_CHECK_HPP
