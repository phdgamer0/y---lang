#pragma once
#include "msvc_compat.hpp" // the GCC builtins used below
#include <atomic>
#include <optional>
#include <string>
namespace ys {
namespace ffi_rt {
void *resolve(std::initializer_list<const char *> libs, const char *symbol, int l, int c);			 // loads the library, finds the symbol: ImportError like the VM
void *free_fn(std::initializer_list<const char *> libs, const char *name, int l, int c);
[[noreturn]] void nul(const char *fn, const char *param, int l, int c);
inline const char *cstr(const std::string &s, const char *fn, const char *param, int l, int c) {
	if (s.find('\0') != std::string::npos) nul(fn, param, l, c);
	return s.c_str();
}
std::string str_result(const char *p, const char *fn, const char *typeText, int l, int c);				 // NULL and bad UTF-8 raise ValueError
std::optional<std::string> str_opt(const char *p, const char *fn, int l, int c);						 // NULL is None
std::string owned_result(char *p, void *freeFn, const char *fn, const char *typeText, int l, int c); // copy, then free
std::optional<std::string> owned_opt(char *p, void *freeFn, const char *fn, int l, int c);
void errno_pre();
void errno_post();
// ThreadAffinityError (docs/ffi.md): an `extern` block inside a function records the thread that ran it; a call from another thread of a function that only threads bound is refused (the VM's rule, src/ffi_call.cpp)
extern std::atomic<bool> g_nested; // some block ran inside a function: until then check_thread costs one relaxed load
extern int (*thread_ident)(std::string &name); // set by the native task glue: the Thread.start thread of the running task (0 and "main" outside one)
void opened(uint64_t decl);     // the block of this declaration ran here (in a function)
void opened_top(uint64_t decl); // ... at program start (a top-level block: free to use in every thread)
void check_thread_slow(uint64_t decl, const char *fn, int l, int c);
inline void check_thread(uint64_t decl, const char *fn, int l, int c) { if (__builtin_expect(g_nested.load(std::memory_order_relaxed), 0)) check_thread_slow(decl, fn, l, c); }
} // namespace ffi_rt
} // namespace ys
