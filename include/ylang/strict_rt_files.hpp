// N3: runtime helpers of the native backend for `Path` / `file` / `Permission` values (docs/native-gap.md). These values are the VM's own objects held as a ys::V.
#pragma once
#include "ylang/strict_rt_bridge.hpp"

namespace ys {
// `for line in f`: what the VM's iteration of a file handle does is `read_lines()` (the rest of the file from the position; same errors)
inline V file_lines(const V &file, int line, int col) { V f = file; return call_method(f, "read_lines", {}, line, col); }
}

namespace ys {
// an operator of a Path / Permission instance: the VM's native method of that magic name (`__divide__`, `__identical__`, `__distinct__`)
inline V obj_op(const char *magic, const V &a, const V &b, int line, int col) { V x = a; return call_method(x, magic, {b}, line, col); }
}

namespace ys {
std::string show_in_list(const V &v); // src/strict_rt_files.cpp
}
