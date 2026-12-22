#pragma once
// N8 (report D204): built-in methods of str, list, dict and set as plain C++ (no ys::mcall, no bridge lock, no V conversion).
// The VM stays the reference: the algorithms are the VM's own (include/ylang/pystring.h is shared) or mirror src/methods_ext_str.cpp /
// src/methods.cpp line by line; every error is raised by the VM's own method (vm_raise), so its type and text are the VM's.
// Included by a generated program only when it uses one of these functions (the emitter sets gUsesMeth).
#include "ylang/strict_rt.hpp"
#include <string>
#include <vector>

namespace ys {
namespace sm {

using SL = std::vector<ys::Cp<std::string>>; // list[str]

inline std::string &lv(std::string &&s) { return s; } // a temporary string as the receiver of an in-place method: it lives to the end of the full expression

// the VM's own method raises the error (and would do the work); never returns
[[noreturn]] void vm_raise(const std::string &s, const char *name, std::initializer_list<V> args, int line, int col);

// ---- tests (no arguments)
bool s_isalpha(const std::string &s);
bool s_isalnum(const std::string &s);
bool s_isdigit(const std::string &s);
bool s_isspace(const std::string &s);
bool s_isupper(const std::string &s);
bool s_islower(const std::string &s);
bool s_isdecimal(const std::string &s); // the VM's isdecimal (sign, digits, one dot)
bool s_isnumeric(const std::string &s);

// ---- search
inline bool s_startswith(const std::string &s, const std::string &p) { return s.size() >= p.size() && s.compare(0, p.size(), p) == 0; }
inline bool s_endswith(const std::string &s, const std::string &p) { return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0; }
inline bool s_contains(const std::string &s, const std::string &p) { return s.find(p) != std::string::npos; }
i64 s_find(const std::string &s, const std::string &sub, i64 start); // find(sub[, start])
i64 s_rfind(const std::string &s, const std::string &sub);
i64 s_index(const std::string &s, const std::string &sub, int line, int col);
i64 s_count(const std::string &s, const std::string &sub, i64 start, i64 end, int nargs, int line, int col);

// ---- pieces
SL s_split(const std::string &s, const std::string &d); // split(d): an empty d gives the characters
SL s_split_ws(const std::string &s); // split(): words
SL s_lines(const std::string &s);
SL s_chars(const std::string &s, int nargs, i64 b, i64 e);
std::tuple<std::string, std::string, std::string> s_partition(const std::string &s, const std::string &sep, bool last, int line, int col);
std::string s_join(const SL &v, const std::string &sep);
std::string s_join_ints(const std::vector<i64> &v, const std::string &sep);

// ---- in place (the receiver changes and is returned) and their `modify_original = false` copies
std::string &s_upper(std::string &s);
std::string &s_lower(std::string &s);
std::string &s_capitalize(std::string &s);
std::string &s_casefold(std::string &s);
std::string &s_title(std::string &s);
std::string &s_swapcase(std::string &s);
std::string s_upper_c(const std::string &s);
std::string s_lower_c(const std::string &s);
std::string s_capitalize_c(const std::string &s);
std::string s_casefold_c(const std::string &s);
// strip / lstrip / rstrip (kind 0 both, 1 left, 2 right; chars = the default set when `dflt`), trim / trim_left / trim_right are the same with the ext table's loop
std::string &s_strip(std::string &s, int kind, const std::string &chars);
std::string s_strip_c(const std::string &s, int kind, const std::string &chars);
std::string &s_trim(std::string &s, int kind, const std::string &chars);
extern const std::string k_ws; // " \t\n\r\v\f"
// ljust / rjust / center (kind 0 / 1 / 2, the VM's base methods), pad_left / pad_right (kind 3 / 4, the ext ones)
std::string &s_just(std::string &s, int kind, i64 width, const std::string &fill, bool hasFill, const char *name, int line, int col);
std::string s_just_c(const std::string &s, int kind, i64 width, const std::string &fill, bool hasFill, const char *name, int line, int col);
std::string &s_zfill(std::string &s, i64 width, const char *name, int line, int col);
std::string &s_repeat(std::string &s, i64 n, int line, int col);
std::string &s_replace(std::string &s, const std::string &from, const std::string &to, int mode, const char *name, int line, int col); // mode 0 all, 1 first, 2 last
std::string &s_remove_prefix(std::string &s, const std::string &p);
std::string &s_remove_suffix(std::string &s, const std::string &p);

} // namespace sm
} // namespace ys
