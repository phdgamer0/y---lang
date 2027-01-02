#pragma once
#ifndef YLANG_STRICT_EMIT_HPP
#define YLANG_STRICT_EMIT_HPP
#include "ast.hpp"
#include <string>
#include <vector>

// The native backend for `#mode=strict` files (stage S3, docs/strict-mode-log-s3.md).
// Input: the program after strictCheckAll accepted it (every Expr has `sty`). Returns true and fills `cpp` when the whole file is inside
// the supported subset; otherwise returns false and describes the first construct outside it (`why`, with its position) so the
// caller falls back to the old backend for the whole file.
extern int gIntOverflow; // `--int-overflow=`: 0 bigint (the VM's rule), 1 raise OverflowError, 2 wrap, for `+ - * // %` and unary minus of plain ints
extern bool gFxRelease; // `--release`: the generated program wraps fixed-width overflow instead of raising
// `--task-stack=N --cleanup-grace=S --task-budget=N --deterministic=SEED` of `ymm -t`: baked into a program that uses native tasks (include/ylang/strict_task.hpp)
void strictSetTaskFlags(const std::string &flags, bool usesSpawn);
// the string methods that change the receiver in place (the VM returns the receiver itself)
bool strInPlaceMethod(const std::string &name);
// N5 (D202): a checked strict program with a route where the VM shares a list / dict / set that the old backend would copy (src/transpiler/strict_share_scan.cpp)
bool strictVmShares(const std::vector<Stmt *> &program, std::string &what, int &line, int &col);
extern std::string gAlsoRefused; // every other refusal of the program just refused (one per function), as `reason at line:col (file F)` lines
extern std::string gOneWorkerWhy; // D214: why the tasks of the program just emitted share one worker (a global variable they use, ...); empty: they run on all of them
bool strictEmitCpp(const std::vector<Stmt *> &program, const std::string &scriptName, std::string &cpp, std::string &why);

#endif
