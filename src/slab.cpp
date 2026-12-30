// The cold half of the small-block allocator (include/ylang/slab.hpp).
//
// Each thread has, per size class, the list it works on (Mag) and one full list put aside. When both are full the older one goes to `central`, where any thread takes it
// back whole: a hand-over costs a lock and two pointers, however long the list is. So a thread that only frees what another one makes keeps at most two lists.
// More than kKeep lists of one class are surplus: their blocks go back to the pages they were cut from, and a page whose blocks are all back serves any class again
// (beyond kSpare such pages the memory returns to the system).
#include "ylang/slab.hpp"
#include <algorithm>
#include <cstdlib>
#include <mutex>
#if defined(__linux__) && __SIZEOF_POINTER__ == 8
#define YS_REGION 1
#include <pthread.h>
#include <sys/mman.h>
#else
#define YS_REGION 0
#endif

namespace ys { namespace slab {
uintptr_t base = 0;
size_t span = 0;
unsigned char *page_class = nullptr;
namespace {
constexpr size_t kPageBytes = (size_t)1 << kPage;
constexpr unsigned kKeep = 16;	// lists per class kept for the other threads
constexpr size_t kSpare = 64;	// empty pages kept with their memory
constexpr int64_t batch(unsigned c) { return (int64_t)(32768 / bytes(c)); } // the length of a full list
struct List { List *next, *next_list; }; // the first block of a list: its second word links the lists of `central`
struct Page {
	void *free;		 // the blocks given back
	Page *next, *prev; // among the pages of the class with such blocks
	Page *next_part; // among the pages a finished thread left half cut
	char *cur;		 // that page: the first block not cut yet
	uint32_t nfree;
	uint32_t cap;	 // the number of blocks; 0 while the page is still being cut
};
struct Central {
	std::mutex mu;
	List *lists = nullptr;
	unsigned nlists = 0;
	Page *pages = nullptr, *part = nullptr;
};
Central central[kClasses];
std::mutex pool_mu; // the pages themselves (taken last, may be held under a class's lock)
Page *pages = nullptr;	// one per page of the range
Page *pool = nullptr; // empty pages (linked by next)
size_t pool_n = 0, used = 0, ready = 0; // pages handed out so far, bytes of the range that may be touched

Page *page_of(const void *p) { return &pages[(reinterpret_cast<uintptr_t>(p) - base) >> kPage]; }
char *page_at(const Page *g) { return reinterpret_cast<char *>(base) + ((size_t)(g - pages) << kPage); }

#if YS_REGION
void lock_all() { for (Central &z : central) z.mu.lock(); pool_mu.lock(); }
void unlock_all() { pool_mu.unlock(); for (Central &z : central) z.mu.unlock(); }
void reserve_range() {
	static bool tried = false;
	if (tried) return;
	tried = true;
	for (size_t bits : {36, 33, 30}) { // 64, 8 or 1 GiB of addresses; memory is used only where a page is cut
		const size_t n = (size_t)1 << bits, np = n >> kPage, meta = np * (sizeof(Page) + 1);
		void *r = mmap(nullptr, n + kPageBytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
		if (r == MAP_FAILED) continue;
		void *m = mmap(nullptr, meta, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
		if (m == MAP_FAILED) { munmap(r, n + kPageBytes); continue; }
		pages = static_cast<Page *>(m);
		page_class = static_cast<unsigned char *>(m) + np * sizeof(Page);
		base = (reinterpret_cast<uintptr_t>(r) + kPageBytes - 1) & ~(uintptr_t)(kPageBytes - 1);
		span = n;
		pthread_atfork(lock_all, unlock_all, unlock_all); // a child may allocate before it calls exec
		return;
	}
}
// an empty page for class c, or null when the range is used up (or was never there)
Page *new_page(unsigned c) {
	std::lock_guard<std::mutex> lk(pool_mu);
	reserve_range();
	Page *g = pool;
	if (g) { pool = g->next; pool_n--; }
	else {
		if ((used + 1) << kPage > span) return nullptr;
		if ((used + 1) << kPage > ready) {
			const size_t step = (size_t)1 << 20;
			if (mprotect(reinterpret_cast<char *>(base) + ready, step, PROT_READ | PROT_WRITE) != 0) return nullptr;
			ready += step;
		}
		g = &pages[used++];
	}
	*g = Page{};
	page_class[g - pages] = (unsigned char)c;
	return g;
}
void drop_page(Page *g) {
	std::lock_guard<std::mutex> lk(pool_mu);
	if (pool_n >= kSpare) madvise(page_at(g), kPageBytes, MADV_DONTNEED);
	g->next = pool;
	pool = g;
	pool_n++;
}
void unlink(Central &z, Page *g) {
	(g->prev ? g->prev->next : z.pages) = g->next;
	if (g->next) g->next->prev = g->prev;
	g->next = g->prev = nullptr;
}
void empty_check(Central &z, Page *g) { // (under z.mu)
	if (!g->cap || g->nfree != g->cap) return;
	unlink(z, g);
	drop_page(g);
}
void all_cut(Central &z, Page *g, unsigned c) { g->cap = (uint32_t)(kPageBytes / bytes(c)); empty_check(z, g); } // from now on the page can become empty (under z.mu)
void to_pages(Central &z, void *p) { // the blocks of a list back to their pages (under z.mu)
	while (p) {
		void *next = *static_cast<void **>(p);
		if (reinterpret_cast<uintptr_t>(p) - base >= span) { std::free(p); p = next; continue; } // made by malloc when the range was used up
		Page *g = page_of(p);
		*static_cast<void **>(p) = g->free;
		g->free = p;
		if (g->nfree++ == 0) {
			g->next = z.pages;
			g->prev = nullptr;
			if (z.pages) z.pages->prev = g;
			z.pages = g;
		}
		empty_check(z, g);
		p = next;
	}
}
#endif

void hand_over(Central &z, List *l) { // (under z.mu)
#if YS_REGION
	if (z.nlists >= kKeep) return to_pages(z, l);
#endif
	l->next_list = z.lists;
	z.lists = l;
	z.nlists++;
}

struct Local {
	List *aside[kClasses] = {};
	char *cur[kClasses] = {}, *end[kClasses] = {}; // the page being cut
	~Local() { // the thread ends: all it holds goes to the others
		for (unsigned c = 0; c < kClasses; c++) {
			List *a = static_cast<List *>(mags[c].head), *b = aside[c];
			mags[c] = Mag();
			aside[c] = nullptr;
			if (!a && !b && !end[c]) continue;
			Central &z = central[c];
			std::lock_guard<std::mutex> lk(z.mu);
			if (a) hand_over(z, a);
			if (b) hand_over(z, b);
#if YS_REGION
			if (cur[c] != end[c]) {
				Page *g = page_of(cur[c]);
				g->cur = cur[c];
				g->next_part = z.part;
				z.part = g;
			} else if (end[c]) all_cut(z, page_of(end[c] - 1), c);
#endif
			cur[c] = end[c] = nullptr;
		}
	}
};
thread_local Local mine;

// a page to cut blocks of class c from; false: there is none, blocks come from malloc one by one
bool start_page(Local &t, unsigned c) {
	const size_t cap = kPageBytes / bytes(c);
#if YS_REGION
	Page *g;
	{
		Central &z = central[c];
		std::lock_guard<std::mutex> lk(z.mu);
		if (t.end[c]) {
			all_cut(z, page_of(t.end[c] - 1), c);
			t.cur[c] = t.end[c] = nullptr;
		}
		if ((g = z.part)) z.part = g->next_part;
	}
	if (g) t.cur[c] = g->cur;
	else if ((g = new_page(c))) t.cur[c] = page_at(g);
	else return false;
	t.end[c] = page_at(g) + cap * bytes(c);
#else
	t.cur[c] = static_cast<char *>(::operator new(kPageBytes));
	t.end[c] = t.cur[c] + cap * bytes(c);
#endif
	return true;
}
void *use(Mag &m, void *l, int64_t room) { // a list becomes the one worked on; its first block is handed out
	m.head = *static_cast<void **>(l);
	m.room = std::max<int64_t>(room, 1);
	return l;
}
} // namespace

void *refill(unsigned c) {
	Mag &m = mags[c];
	Local &t = mine;
	if (List *l = t.aside[c]) { t.aside[c] = nullptr; return use(m, l, 1); }
	Central &z = central[c];
	{
		std::lock_guard<std::mutex> lk(z.mu);
		if (List *l = z.lists) { z.lists = l->next_list; z.nlists--; return use(m, l, 1); }
#if YS_REGION
		if (Page *g = z.pages) {
			void *l = g->free;
			const int64_t n = g->nfree;
			g->free = nullptr;
			g->nfree = 0;
			unlink(z, g);
			return use(m, l, batch(c) - n + 1);
		}
#endif
	}
	const size_t sz = bytes(c);
	if (t.cur[c] == t.end[c] && !start_page(t, c)) {
		void *p = std::malloc(sz);
		if (!p) throw std::bad_alloc();
		m.room = batch(c);
		return p;
	}
	// 4 KiB at a time: a small program touches little memory
	const size_t n = std::min<size_t>({(size_t)batch(c), std::max<size_t>(4096 / sz, 4), (size_t)(t.end[c] - t.cur[c]) / sz});
	char *b = t.cur[c];
	t.cur[c] += n * sz;
	for (size_t i = 1; i < n; i++) *reinterpret_cast<void **>(b + i * sz) = i + 1 < n ? b + (i + 1) * sz : nullptr;
	m.head = n > 1 ? b + sz : nullptr;
	m.room = batch(c) - (int64_t)(n - 1);
	return b;
}
void rotate(unsigned c) {
	Mag &m = mags[c];
	List *full = static_cast<List *>(m.head), *old = mine.aside[c];
	m.head = nullptr;
	m.room = batch(c);
	mine.aside[c] = full;
	if (!old) return;
	Central &z = central[c];
	std::lock_guard<std::mutex> lk(z.mu);
	hand_over(z, old);
}
} } // namespace ys::slab
