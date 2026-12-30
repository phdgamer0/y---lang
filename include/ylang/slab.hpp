// The small-block allocator of native programs: size classes, a list of free blocks per class and thread, one `mov` pair per call.
// Objects and shared cells use it inline (ys::slab::alloc with a constant size); on Linux strict_new.hpp puts it behind the program's `operator new`
// as well, so strings and lists use it too. The cold half (src/slab.cpp) moves surplus lists between threads in O(1), and gives pages back to the system.
#pragma once
#ifdef YLANG_HOST_TABLE
#error "not for libraries: the allocator of native programs"
#endif
#include "msvc_compat.hpp" // the GCC builtins used below
#include <cstddef>
#include <cstdint>
#include <new>
#ifdef YS_SLAB // (forced: the test of the allocator itself under a sanitizer)
#elif defined(YS_NO_SLAB) || defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) // a sanitizer sees nothing inside a block: the plain `new`
#define YS_SLAB 0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define YS_SLAB 0
#endif
#endif
#ifndef YS_SLAB
#define YS_SLAB 1
#endif
#ifndef YS_TLS
#if defined(__GNUC__) || defined(__clang__)
#define YS_TLS thread_local __attribute__((tls_model("initial-exec")))
#else
#define YS_TLS thread_local
#endif
#endif
namespace ys { namespace slab {
constexpr size_t kMax = 512;
constexpr unsigned kClasses = 65;
// blocks of 16, 24, 32, .. 512 bytes. A size that is a multiple of 16 gets blocks aligned to 16, the others to 8.
constexpr unsigned cls(size_t n) { return (unsigned)((n + 7) >> 3); }
constexpr size_t bytes(unsigned c) { return c < 2 ? 16 : (size_t)c * 8; }
struct Mag { // the free blocks of one class on this thread
	void *head = nullptr;
	int64_t room = 1; // how many more fit before the list is handed on (rotate)
};
inline YS_TLS Mag mags[kClasses];
__attribute__((noinline, cold)) void *refill(unsigned c); // the list is empty: another one (kept, or given back by some thread), or new memory; returns a block
__attribute__((noinline, cold)) void rotate(unsigned c);  // the list is full: it is put aside, the one put aside before goes to the other threads
__attribute__((always_inline)) inline void *take(unsigned c) {
	Mag &m = mags[c];
	void *p = m.head;
	if (__builtin_expect(p != nullptr, 1)) {
		m.head = *(void **)p;
		++m.room;
		return p;
	}
	return refill(c);
}
__attribute__((always_inline)) inline void give(void *p, unsigned c) {
	Mag &m = mags[c];
	*(void **)p = m.head;
	m.head = p;
	if (__builtin_expect(--m.room == 0, 0)) rotate(c);
}
inline void *alloc(size_t n) { return __builtin_expect(n > kMax, 0) ? ::operator new(n) : take(cls(n)); }
inline void release(void *p, size_t n) {
	if (__builtin_expect(n > kMax, 0)) ::operator delete(p);
	else give(p, cls(n));
}
// where the blocks lie (Linux: one reserved range of addresses, so that `operator delete(p)` finds the class of p; empty when it could not be reserved)
constexpr unsigned kPage = 16; // pages of 64 KiB
extern uintptr_t base;
extern size_t span;
extern unsigned char *page_class;
} } // namespace ys::slab
