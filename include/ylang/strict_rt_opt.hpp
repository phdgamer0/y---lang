#pragma once
#include "msvc_compat.hpp" // the GCC builtins used below
#include "ylang/strict_rt_func.hpp"
namespace ys {
// ---------------------------------------------------------------------------------------------------- enum helpers (docs/strict-mode-log-s6.md)
inline std::string enum_str(int64_t v) { return std::to_string(v); }
inline std::string enum_str(const std::string &s) { return s; }
template <class V> inline std::string enum_name(const std::vector<std::pair<V, const char *>> &t, const V &v, const char *en, int line, int col) {
	for (auto &p : t) if (p.first == v) return p.second;
	raise("KeyError", std::string(en) + " has no member with value " + enum_str(v), line, col);
}
template <class V> inline bool enum_has(const std::vector<V> &t, const V &v) { return std::find(t.begin(), t.end(), v) != t.end(); }
template <class V> inline V enum_value(const std::vector<std::pair<std::string, V>> &t, const std::string &n, const char *en, int line, int col) {
	for (auto &p : t) if (p.first == n) return p.second;
	raise("KeyError", std::string(en) + " has no member named '" + n + "'", line, col);
}

// ---------------------------------------------------------------------------------------------------- `T | None` (docs/strict-mode-log-s6.md)
template <class T> inline T unopt(const std::optional<T> &o) { if (__builtin_expect(!o, 0)) raise("TypeError", "internal: an optional that was narrowed holds None", 0, 0); return *o; }
template <class T> inline T &unopt(std::optional<T> &o) { if (__builtin_expect(!o, 0)) raise("TypeError", "internal: an optional that was narrowed holds None", 0, 0); return *o; } // the value in its place: `u.append(..)`, `u[0] = ..` change the variable
inline bool tv(i64 x) { return x != 0; }
inline bool tv(double x) { return x != 0.0; }
inline bool tv(bool x) { return x; }
inline bool tv(const std::string &x) { return !x.empty(); }
template <class T> inline bool opt_truthy(const std::optional<T> &o) { return o && tv(*o); }
// a tuple literal with an int element that outgrew 64 bits, stored through a typed name or returned (the VM's wording; the boxes are freed)
[[noreturn]] void raise_tuple_big_(const std::string &pre, const std::string &expected, const std::vector<std::string> &names, const std::vector<I> &vals, int line, int col);
inline void raise_tuple_big(const char *pre, const char *expected, std::initializer_list<const char *> names, std::initializer_list<I> vals, int line, int col) {
	bool bad = false;
	for (const I &v : vals) bad = bad || v.b != nullptr;
	if (__builtin_expect(bad, 0)) raise_tuple_big_(pre, expected, std::vector<std::string>(names.begin(), names.end()), std::vector<I>(vals), line, col);
}
inline std::string fmt_x(i64 v) { return fmt_i(v); }
inline std::string fmt_x(double v) { return fmt_f(v); }
inline std::string fmt_x(bool v) { return fmt_b(v); }
inline std::string fmt_x(const std::string &v) { return v; }
template <class T> inline std::string fmt_opt(const std::optional<T> &o) { return o ? fmt_x(*o) : std::string("None"); }

} // namespace ys
