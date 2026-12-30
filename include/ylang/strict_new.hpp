// `operator new` / `operator delete` of a native program: small blocks come from ys::slab (slab.hpp). Included once, by the program's own C++ file.
// Linux only: there every shared library of the process calls the program's operators; elsewhere a block could be made by one pair and freed by another.
#pragma once
#include "msvc_compat.hpp" // the GCC builtins used below
#include "ylang/slab.hpp"
#if defined(__linux__) && YS_SLAB && !defined(YS_SYSTEM_NEW)
#include <cstdlib>
void *operator new(std::size_t n) {
	if (__builtin_expect(n <= ys::slab::kMax, 1)) return ys::slab::take((unsigned)(((n + 15) >> 4) * 2));
	for (;;) {
		if (void *p = std::malloc(n)) return p;
		std::new_handler h = std::get_new_handler();
		if (!h) throw std::bad_alloc();
		h();
	}
}
void operator delete(void *p) noexcept {
	const std::uintptr_t at = (std::uintptr_t)p - ys::slab::base;
	if (at < ys::slab::span) ys::slab::give(p, ys::slab::page_class[at >> ys::slab::kPage]);
	else std::free(p);
}
void operator delete(void *p, std::size_t n) noexcept {
	if (__builtin_expect(n > ys::slab::kMax, 0)) std::free(p);
	else if (p) ys::slab::give(p, (unsigned)(((n + 15) >> 4) * 2));
}
void *operator new(std::size_t n, const std::nothrow_t &) noexcept {
	try { return ::operator new(n); } catch (...) { return nullptr; }
}
void *operator new[](std::size_t n) { return ::operator new(n); }
void *operator new[](std::size_t n, const std::nothrow_t &t) noexcept { return ::operator new(n, t); }
void operator delete[](void *p) noexcept { ::operator delete(p); }
void operator delete[](void *p, std::size_t n) noexcept { ::operator delete(p, n); }
void operator delete(void *p, const std::nothrow_t &) noexcept { ::operator delete(p); }
void operator delete[](void *p, const std::nothrow_t &) noexcept { ::operator delete(p); }
#endif
