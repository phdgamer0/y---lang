// Native task runtime: see include/ylang/task_rt.hpp. Where there are no native tasks (task_platform.hpp) this file is empty.
#include "task_platform.hpp"
#ifdef YS_NATIVE_TASKS
#include "task_rt.hpp"

#include <cxxabi.h>
#include <errno.h>
#include <signal.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#ifdef YS_IO_POLL
#include <poll.h>
#else
#include <sys/epoll.h>
#include <sys/timerfd.h>
#endif
#ifdef YS_CTX_UCONTEXT
#include <ucontext.h>
#endif
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0 // macOS has no such flag
#endif
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <new>
#include <vector>

#if defined(__SANITIZE_ADDRESS__)
#define YS_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define YS_ASAN 1
#endif
#endif
#ifdef YS_ASAN
#include <sanitizer/asan_interface.h>
#include <sanitizer/common_interface_defs.h>
#endif

#ifndef YS_CTX_UCONTEXT
extern "C" void ys_ctx_switch(void **save_sp, void *new_sp);
extern "C" void ys_ctx_entry();
#endif

namespace ys {

int g_budget = 10000;
bool g_prio_used = false;
char *g_stack_limit = nullptr;
static const ContextHooks *g_hooks = nullptr;
static bool (*g_quiesce)() = nullptr;

enum State : uint8_t { READY, RUNNING, BLOCKED, SLEEPING, IOWAIT, DONE };

struct Ctx {
#ifdef YS_CTX_UCONTEXT
	ucontext_t uc;
	bool fresh = false; // a task that has not run yet: its first switch-in starts ys_task_boot
#endif
	void *sp = nullptr;
	void *fake = nullptr; // ASan fake-stack handle
	char *lo = nullptr;   // stack bounds, needed by ASan
	size_t size = 0;
};

void tls_destroy(int key, void *p);

namespace {

constexpr size_t kGuard = 4096;     // lowest page of every slot: PROT_NONE when the slot is guarded
constexpr size_t kHeadroom = 16384; // software limit sits this far above the guard: raising an exception on a nearly full stack needs ~12 KB (the unwinder), glibc lazy binding ~4 KB; the slot is that much larger, the usable stack stays as set
constexpr size_t kChunkSlots = 256;

} // namespace

struct JoinState {
	Task *task = nullptr;
	int refs = 2; // the task and the handle
	bool done = false, observed = false, deadline_hit = false;
	std::exception_ptr exc;
	WaitList waiters;
};

struct Task {
	Ctx ctx; // first member: boot() receives the Task
	Task *next = nullptr, *prev = nullptr;
	WaitList *wq = nullptr;
	Task *anext = nullptr, *aprev = nullptr; // all live tasks
	std::function<void()> fn;
	JoinState *js = nullptr;
	char *slot = nullptr, *limit = nullptr;
	std::vector<void *> tls;
	std::pair<int64_t, uint64_t> tkey{0, 0};
	int io_fd = -1;
	uint32_t io_events = 0;
	State state = READY;
	bool cancelled = false;
	bool pooled = true;     // false: the root's own region (not returned to the pool)
	bool shield = false;    // waits are not cancelled while set (a CancelledError handler)
	bool timed_out = false; // block_on_until: the timer fired before a wake
	bool deadline_hit = false, has_dl = false; // cancel_after: the deadline fired (the cancellation is a DeadlineError) / a deadline timer is pending
	int8_t prio = 1, base = 1;                 // 0 low, 1 normal, 2 high: the level now (after inheritance) and the task's own
	std::pair<int64_t, uint64_t> dkey{0, 0};
	void *user = nullptr;   // the context hooks' state of this task
};

namespace {

struct EhGlobals { // libstdc++ and libc++abi both start __cxa_eh_globals with these two fields
	void *caught;
	unsigned uncaught;
};
inline EhGlobals *eh() { return reinterpret_cast<EhGlobals *>(abi::__cxa_get_globals()); }

struct Chunk {
	char *base;
	size_t bytes;
};

struct Pool {
	size_t stack = 64 * 1024, guard_slots = 20000, guarded = 0, hot_keep = 1024;
	size_t slot_bytes = 0, mapped = 0;
	std::vector<char *> freel;
	std::vector<Chunk> chunks;
	size_t fresh = kChunkSlots; // used slots in the newest chunk
	bool started = false;
};

struct TimerLess {
	bool operator()(const std::pair<int64_t, uint64_t> &a, const std::pair<int64_t, uint64_t> &b) const { return a < b; }
};

struct Sched {
	Ctx ctx;
	std::deque<Task *> runq; // the normal level (the only queue of a program that never uses `at`)
	std::deque<Task *> rq_lo, rq_hi;
	uint64_t decisions = 0;
	std::map<std::pair<int64_t, uint64_t>, Task *, TimerLess> dls; // cancel_after deadlines
	Task *cur = nullptr, *live_head = nullptr;
	size_t live = 0;
	std::map<std::pair<int64_t, uint64_t>, Task *, TimerLess> timers;
	uint64_t timer_seq = 1;
	int epfd = -1, tfd = -1;
	size_t io_waiters = 0;
#ifdef YS_IO_POLL
	std::vector<Task *> iow; // the tasks parked in wait_fd (YS_IO_POLL: no epoll, poll(2) over this list)
#endif
	bool det = false, running = false, root_done = false, draining = false, deadlock = false;
	uint64_t rng = 0;
	int64_t vclock = 0;
	int budget = 10000;
	Task *root = nullptr;
	uint32_t iter = 0;
	Pool pool;
	Stats st;
	~Sched() {
		if (epfd >= 0) close(epfd);
		if (tfd >= 0) close(tfd);
		for (auto &c : pool.chunks) munmap(c.base, c.bytes);
	}
};
Sched S;

uint64_t next_rand() {
	uint64_t z = (S.rng += 0x9E3779B97F4A7C15ull);
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
	return z ^ (z >> 31);
}

int64_t real_now() {
	timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return int64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

// ---- stack overflow: guard page fault -> RecursionError text --------------------------------------------
StackOverflowHook g_hook = nullptr;
struct sigaction g_old_segv;
alignas(16) char g_altstack[64 * 1024];

void put(const char *s) {
	size_t n = 0;
	while (s[n]) n++;
	ssize_t r = write(2, s, n);
	(void)r;
}
void default_hook(size_t bytes) {
	char num[24];
	int i = 23;
	num[i] = 0;
	size_t kb = bytes / 1024;
	do { num[--i] = char('0' + kb % 10); kb /= 10; } while (kb);
	put("RecursionError: Maximum recursion depth exceeded (task stack of ");
	put(num + i);
	put(" KB used up). Check the base case of the recursive function.\nProgram crashed: process exit status 1\n");
}
[[noreturn]] void overflow(size_t stack_bytes) {
	(g_hook ? g_hook : default_hook)(stack_bytes);
	_exit(1);
}

bool in_guard(uintptr_t a) {
	for (auto &c : S.pool.chunks) {
		uintptr_t b = reinterpret_cast<uintptr_t>(c.base);
		if (a >= b && a < b + c.bytes) return (a - b) % S.pool.slot_bytes < kGuard;
	}
	return false;
}

void segv(int sig, siginfo_t *si, void *uc) {
	if (in_guard(reinterpret_cast<uintptr_t>(si->si_addr))) overflow(S.pool.stack);
	if (g_old_segv.sa_flags & SA_SIGINFO) {
		g_old_segv.sa_sigaction(sig, si, uc);
	} else if (g_old_segv.sa_handler != SIG_DFL && g_old_segv.sa_handler != SIG_IGN) {
		g_old_segv.sa_handler(sig);
	} else {
		signal(SIGSEGV, SIG_DFL); // returning re-runs the faulting instruction with the default action
	}
}

void install_handler() {
	stack_t old;
	if (sigaltstack(nullptr, &old) == 0 && (old.ss_flags & SS_DISABLE)) {
		stack_t ss{};
		ss.ss_sp = g_altstack;
		ss.ss_size = sizeof g_altstack;
		sigaltstack(&ss, nullptr);
	}
	struct sigaction sa{};
	sa.sa_sigaction = segv;
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGSEGV, &sa, &g_old_segv);
}

// ---- stack pool -----------------------------------------------------------------------------------------
void pool_init() {
	Pool &p = S.pool;
	if (!p.started) {
		p.started = true;
		p.slot_bytes = p.stack + kGuard + kHeadroom;
		install_handler();
	}
}
char *g_next_slot = nullptr; // run(root, slot, bytes): the root task runs on this region instead of a pooled stack
size_t g_next_bytes = 0;
char *pool_alloc() {
	Pool &p = S.pool;
	pool_init();
	if (!p.freel.empty()) {
		char *s = p.freel.back();
		p.freel.pop_back();
		return s;
	}
	if (p.fresh == kChunkSlots) {
		size_t bytes = kChunkSlots * p.slot_bytes;
		void *m = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
		if (m == MAP_FAILED) {
			perror("ys: mmap task stacks");
			abort();
		}
#ifdef MADV_NOHUGEPAGE
		madvise(m, bytes, MADV_NOHUGEPAGE); // THP would commit 2 MB per touched stack
#endif
		p.chunks.push_back({static_cast<char *>(m), bytes});
		p.fresh = 0;
	}
	char *s = p.chunks.back().base + p.slot_bytes * p.fresh++;
	if (p.guarded < p.guard_slots && mprotect(s, kGuard, PROT_NONE) == 0) p.guarded++;
	S.st.stacks_mapped++;
	return s;
}

void pool_release(char *s) {
	Pool &p = S.pool;
#ifdef YS_ASAN
	ASAN_UNPOISON_MEMORY_REGION(s + kGuard, p.slot_bytes - kGuard); // dead frames leave stale redzones
#endif
	// shortcut: a hot slot keeps whatever a deep task touched; trim only beyond hot_keep free slots
	if (p.freel.size() >= p.hot_keep) madvise(s + kGuard, p.slot_bytes - kGuard, MADV_DONTNEED);
	p.freel.push_back(s);
}

// ---- switching --------------------------------------------------------------------------------------------
#ifdef YS_CTX_UCONTEXT
Task *g_boot = nullptr; // the task whose first switch-in is under way (ucontext entry functions take no pointer)
#endif
void do_switch(Ctx &from, Ctx &to, bool dead = false) {
	EhGlobals saved = *eh(); // __cxa globals are per thread, not per task: a yield inside a catch block must not leak
	int e = errno;
	void *to_sp = to.sp;
#ifdef YS_ASAN
	__sanitizer_start_switch_fiber(dead ? nullptr : &from.fake, to.lo, to.size);
#endif
#ifdef YS_CTX_UCONTEXT
	if (to.fresh) { to.fresh = false; g_boot = reinterpret_cast<Task *>(&to); } // Ctx is the first member of Task
	swapcontext(&from.uc, &to.uc);
#else
	ys_ctx_switch(&from.sp, to_sp);
#endif
#ifdef YS_ASAN
	__sanitizer_finish_switch_fiber(from.fake, nullptr, nullptr);
#endif
	*eh() = saved;
	errno = e;
	(void)dead;
}

void make_ready(Task *t) {
	t->state = READY;
	if (!g_prio_used) S.runq.push_back(t);
	else (t->prio == 1 ? S.runq : t->prio == 2 ? S.rq_hi : S.rq_lo).push_back(t);
}
bool runq_empty() { return S.runq.empty() && (!g_prio_used || (S.rq_lo.empty() && S.rq_hi.empty())); }
bool tm_empty() { return S.timers.empty() && S.dls.empty(); }
int64_t tm_next() { // the earliest wait timer or deadline (not empty)
	if (S.dls.empty()) return S.timers.begin()->first.first;
	if (S.timers.empty()) return S.dls.begin()->first.first;
	return std::min(S.timers.begin()->first.first, S.dls.begin()->first.first);
}

void wl_push(WaitList &wl, Task *t) {
	t->next = nullptr;
	t->prev = wl.tail;
	(wl.tail ? wl.tail->next : wl.head) = t;
	wl.tail = t;
	t->wq = &wl;
}
void wl_unlink(Task *t) {
	WaitList &wl = *t->wq;
	(t->prev ? t->prev->next : wl.head) = t->next;
	(t->next ? t->next->prev : wl.tail) = t->prev;
	t->next = t->prev = nullptr;
	t->wq = nullptr;
}

// Pull a parked task out of whatever it waits on and make it runnable.
void wake(Task *t) {
	if (t->wq) wl_unlink(t);
	if (t->state == SLEEPING) S.timers.erase(t->tkey);
	if (t->state == IOWAIT) {
#ifdef YS_IO_POLL
		S.iow.erase(std::remove(S.iow.begin(), S.iow.end(), t), S.iow.end());
#else
		epoll_ctl(S.epfd, EPOLL_CTL_DEL, t->io_fd, nullptr);
#endif
		S.io_waiters--;
	}
	make_ready(t);
}

void park() {
	Task *t = S.cur;
	do_switch(t->ctx, S.ctx);
	if (t->cancelled && !t->shield) throw Cancelled();
}

Task *need_task(const char *what) {
	if (!S.cur) throw std::logic_error(std::string("ys::") + what + " outside a task");
	return S.cur;
}

// ---- timers and IO ----------------------------------------------------------------------------------------
#ifdef YS_IO_POLL
void ensure_epoll() {}
#else
void ensure_epoll() {
	if (S.epfd >= 0) return;
	S.epfd = epoll_create1(EPOLL_CLOEXEC);
	S.tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
	epoll_event ev{};
	ev.events = EPOLLIN;
	ev.data.ptr = nullptr; // null = the timerfd
	epoll_ctl(S.epfd, EPOLL_CTL_ADD, S.tfd, &ev);
}
#endif

void cancel_task(Task *t);
void fire_timers() {
	int64_t n = S.det ? S.vclock : real_now();
	while (!S.dls.empty() && S.dls.begin()->first.first <= n) { // a deadline cancels its task (as Handle::cancel, but the error is a DeadlineError)
		Task *t = S.dls.begin()->second;
		S.dls.erase(S.dls.begin());
		t->has_dl = false;
		t->deadline_hit = true;
		cancel_task(t);
	}
	while (!S.timers.empty() && S.timers.begin()->first.first <= n) {
		Task *t = S.timers.begin()->second;
		S.timers.erase(S.timers.begin());
		if (t->wq) {
			wl_unlink(t); // block_on_until: the timer wins
			t->timed_out = true;
		}
		make_ready(t);
	}
}

#ifdef YS_IO_POLL
void poll_io(int timeout_ms) {
	std::vector<pollfd> fds(S.iow.size());
	for (size_t i = 0; i < S.iow.size(); i++) {
		fds[i].fd = S.iow[i]->io_fd;
		fds[i].events = (short)(((S.iow[i]->io_events & 1u) ? POLLIN : 0) | ((S.iow[i]->io_events & 4u) ? POLLOUT : 0)); // the numbers are the epoll ones: 1 in, 4 out
		fds[i].revents = 0;
	}
	int n;
	do n = poll(fds.data(), (nfds_t)fds.size(), timeout_ms); while (n < 0 && errno == EINTR);
	if (n <= 0) return;
	std::vector<Task *> still;
	for (size_t i = 0; i < fds.size(); i++) {
		Task *t = S.iow[i];
		if (!fds[i].revents) { still.push_back(t); continue; }
		t->io_events = (uint32_t)(((fds[i].revents & POLLIN) ? 1u : 0u) | ((fds[i].revents & POLLOUT) ? 4u : 0u) | ((fds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) ? 8u | 16u : 0u));
		S.io_waiters--;
		make_ready(t);
	}
	S.iow.swap(still);
}
#else
void poll_io(int timeout_ms) {
	epoll_event evs[32];
	int n;
	do n = epoll_wait(S.epfd, evs, 32, timeout_ms); while (n < 0 && errno == EINTR);
	for (int i = 0; i < n; i++) {
		if (!evs[i].data.ptr) {
			uint64_t x;
			ssize_t r = read(S.tfd, &x, sizeof x);
			(void)r;
			continue;
		}
		Task *t = static_cast<Task *>(evs[i].data.ptr);
		t->io_events = evs[i].events;
		S.io_waiters--;
		make_ready(t);
	}
}
#endif

// Non-blocking look at timers and IO.
void poll_now() {
	if (!tm_empty()) fire_timers();
	if (S.io_waiters) poll_io(0);
}

// Nothing is runnable: wait for the earliest timer or an IO event.
void idle_wait() {
	if (S.det) {
		if (S.io_waiters) {
			poll_io(0);
			if (!runq_empty()) return;
		}
		if (!tm_empty()) {
			S.vclock = std::max(S.vclock, tm_next()); // virtual clock: jump, never sleep
			fire_timers();
			return;
		}
		poll_io(-1);
		return;
	}
#ifdef YS_IO_POLL
	int to = -1;
	if (!tm_empty()) to = (int)std::min<int64_t>(std::max<int64_t>((tm_next() - real_now() + 999999) / 1000000, 0), 1 << 30); // rounded up: never wake early
	poll_io(to);
	fire_timers();
#else
	ensure_epoll();
	itimerspec its{};
	if (!tm_empty()) {
		int64_t w = std::max<int64_t>(tm_next(), 1);
		its.it_value.tv_sec = w / 1000000000;
		its.it_value.tv_nsec = w % 1000000000;
	}
	timerfd_settime(S.tfd, TFD_TIMER_ABSTIME, &its, nullptr);
	poll_io(-1);
	fire_timers();
#endif
}

// ---- task life --------------------------------------------------------------------------------------------
void report_unjoined(JoinState *js) {
	if (!js->exc || js->observed) return;
	try {
		std::rethrow_exception(js->exc);
	} catch (const Cancelled &) {
	} catch (const std::exception &e) {
		fprintf(stderr, "ys: a task nobody joined failed: %s\n", e.what());
	} catch (...) {
		fprintf(stderr, "ys: a task nobody joined failed\n");
	}
}
void js_release(JoinState *js) {
	if (--js->refs == 0) delete js;
}

void ys_task_boot(Task *t) {
#ifdef YS_ASAN
	const void *bo;
	size_t sz;
	__sanitizer_finish_switch_fiber(nullptr, &bo, &sz); // the scheduler's stack, learned from the first switch
	S.ctx.lo = static_cast<char *>(const_cast<void *>(bo));
	S.ctx.size = sz;
#endif
	*eh() = EhGlobals{nullptr, 0};
	try {
		t->fn();
	} catch (...) {
		t->js->exc = std::current_exception();
	}
	t->fn = nullptr; // closure state dies on the task's own stack
	if (t->has_dl) { S.dls.erase(t->dkey); t->has_dl = false; }
	for (size_t i = 0; i < t->tls.size(); i++)
		if (t->tls[i]) {
			void *p = t->tls[i];
			t->tls[i] = nullptr;
			tls_destroy(int(i), p);
		}
	JoinState *js = t->js;
	js->done = true;
	js->deadline_hit = t->deadline_hit;
	js->task = nullptr;
	if (js->refs == 1) report_unjoined(js);
	wake_all(js->waiters);
	if (t == S.root) S.root_done = true;
	js_release(js);
	(t->aprev ? t->aprev->anext : S.live_head) = t->anext;
	if (t->anext) t->anext->aprev = t->aprev;
	S.live--;
	t->state = DONE;
	do_switch(t->ctx, S.ctx, true);
	abort();
}

#ifdef YS_CTX_UCONTEXT
void uc_entry() { ys_task_boot(g_boot); }
#endif

void reap(Task *t) {
	char *slot = t->slot;
	bool pooled = t->pooled;
	t->~Task();
	if (pooled) pool_release(slot);
}

void cancel_task(Task *t) {
	t->cancelled = true;
	if (t->state == BLOCKED || t->state == SLEEPING || t->state == IOWAIT) wake(t);
}

void cancel_all() {
	// Tasks that run now may spawn or finish, so collect first.
	std::vector<Task *> all;
	for (Task *t = S.live_head; t; t = t->anext) all.push_back(t);
	for (Task *t : all) cancel_task(t);
}

Task *pick() {
	std::deque<Task *> *q = &S.runq;
	if (g_prio_used) { // high before normal before low; every 61st decision takes from the lowest non-empty level, so nothing starves
		std::deque<Task *> *qs[3] = {&S.rq_lo, &S.runq, &S.rq_hi};
		int lvl = -1;
		if (++S.decisions % 61 == 0)
			for (int i = 0; i < 3 && lvl < 0; i++) if (!qs[i]->empty()) lvl = i;
		for (int i = 2; i >= 0 && lvl < 0; i--) if (!qs[i]->empty()) lvl = i;
		q = qs[lvl];
	}
	size_t n = q->size();
	if (S.det && n > 1) std::swap((*q)[next_rand() % n], (*q)[0]);
	Task *t = q->front();
	q->pop_front();
	return t;
}

void loop() {
	for (;;) {
		if (S.live == 0) return;
		if (S.root_done && !S.draining) {
			S.draining = true;
			cancel_all();
		}
		if (runq_empty()) {
			poll_now();
			if (runq_empty()) {
				if (tm_empty() && S.io_waiters == 0) {
					if (g_quiesce && !S.draining && g_quiesce()) continue; // the host woke a task with a DeadlockError
					if (S.deadlock) return; // cancelled tasks blocked again: give up rather than spin
					S.deadlock = true;
					cancel_all();
				} else {
					idle_wait();
				}
				continue;
			}
		} else if ((++S.iter & 31) == 0 && (!tm_empty() || S.io_waiters)) {
			poll_now();
		}
		Task *t = pick();
		t->state = RUNNING;
		S.cur = t;
		g_stack_limit = t->limit;
		g_budget = S.budget;
		S.st.switches++;
		if (g_hooks) g_hooks->enter(t->user);
		do_switch(S.ctx, t->ctx);
		S.cur = nullptr;
		g_stack_limit = nullptr;
		if (g_hooks) {
			g_hooks->leave(t->user);
			if (t->state == DONE) g_hooks->destroy(t->user);
		}
		if (t->state == DONE) reap(t);
	}
}

std::vector<TlsDtor> &tls_dtors() {
	static std::vector<TlsDtor> v;
	return v;
}
struct MainTls {
	std::vector<void *> v;
	~MainTls() {
		for (size_t i = 0; i < v.size(); i++)
			if (v[i]) tls_dtors()[i](v[i]);
	}
};
MainTls &main_tls() {
	static MainTls m;
	return m;
}

} // namespace

void tls_destroy(int key, void *p) { tls_dtors()[key](p); }

// ---- public API ---------------------------------------------------------------------------------------------
void set_task_stack(size_t bytes) {
	if (S.pool.started) throw std::logic_error("ys::set_task_stack after the first task");
	S.pool.stack = std::max<size_t>(16384, (bytes + 4095) & ~size_t(4095));
}
void set_guard_slots(size_t n) { S.pool.guard_slots = n; }
void set_deterministic(uint64_t seed) {
	S.det = true;
	S.rng = seed;
	S.vclock = 0;
}
void set_context_hooks(const ContextHooks *h) { g_hooks = h; }
void set_budget(int n) { S.budget = std::max(1, n); }
void set_stack_overflow_hook(StackOverflowHook h) { g_hook = h; }
void stack_overflow_now() { overflow(S.pool.stack); }

bool in_task() { return S.cur != nullptr; }
bool task_deadline_hit(Task *t) { return t && t->deadline_hit; }
int task_prio(Task *t) { return t->prio; }
int task_base_prio(Task *t) { return t->base; }
void set_task_prio(Task *t, int p) { // inheritance: the level a task runs at now (a queued one moves to the new level's queue)
	if (t->prio == p) return;
	if (t->state == READY) {
		std::deque<Task *> &q = t->prio == 1 ? S.runq : t->prio == 2 ? S.rq_hi : S.rq_lo;
		auto it = std::find(q.begin(), q.end(), t);
		if (it != q.end()) q.erase(it);
		t->prio = (int8_t)p;
		make_ready(t);
		return;
	}
	t->prio = (int8_t)p;
}
bool cancelled() { return S.cur && S.cur->cancelled; }
void check_cancel() {
	if (S.cur && S.cur->cancelled && !S.cur->shield) throw Cancelled();
}
void set_shield(bool on) {
	if (S.cur) S.cur->shield = on;
}
bool cancel_pending() { return S.cur && S.cur->cancelled; }
Task *current_task_ptr() { return S.cur; }
void wake_task(Task *t) {
	if (t->state == BLOCKED || t->state == SLEEPING || t->state == IOWAIT) wake(t);
}
void set_quiesce_hook(bool (*h)()) { g_quiesce = h; }
int64_t now_ns() { return S.det ? S.vclock : real_now(); }

void sync_point() {
	if (S.det && S.cur && (next_rand() & 3) == 0) yield(); // design 12.1: default switch chance 1/4
}

void yield() {
	Task *t = need_task("yield");
	check_cancel();
	if (runq_empty()) poll_now();
	if (runq_empty()) return;
	make_ready(t);
	park();
}

void block_on(WaitList &wl) {
	Task *t = need_task("block_on");
	check_cancel();
	wl_push(wl, t);
	t->state = BLOCKED;
	park();
}
bool wake_one(WaitList &wl) {
	Task *t = wl.head;
	if (!t) return false;
	wl_unlink(t);
	if (t->state == SLEEPING) S.timers.erase(t->tkey); // block_on_until
	make_ready(t);
	return true;
}
void wake_all(WaitList &wl) {
	while (wake_one(wl)) {
	}
}

void sleep_ns(int64_t ns) {
	Task *t = need_task("sleep_ns");
	sync_point();
	check_cancel();
	if (ns <= 0) return yield();
	t->tkey = {now_ns() + ns, S.timer_seq++};
	S.timers[t->tkey] = t;
	t->state = SLEEPING;
	park();
}

bool block_on_until(WaitList &wl, int64_t deadline_ns) {
	Task *t = need_task("block_on_until");
	check_cancel();
	t->timed_out = false;
	wl_push(wl, t);
	t->tkey = {deadline_ns, S.timer_seq++};
	S.timers[t->tkey] = t;
	t->state = SLEEPING;
	park();
	return t->timed_out;
}

uint32_t wait_fd(int fd, uint32_t events) {
	Task *t = need_task("wait_fd");
	check_cancel();
#ifdef YS_IO_POLL
	t->io_events = events;
	S.iow.push_back(t);
#else
	ensure_epoll();
	epoll_event ev{};
	ev.events = events | EPOLLONESHOT;
	ev.data.ptr = t;
	if (epoll_ctl(S.epfd, EPOLL_CTL_ADD, fd, &ev) != 0 && (errno != EEXIST || epoll_ctl(S.epfd, EPOLL_CTL_MOD, fd, &ev) != 0))
		throw std::runtime_error(std::string("ys::wait_fd: epoll_ctl: ") + strerror(errno));
#endif
	t->io_fd = fd;
	t->state = IOWAIT;
	S.io_waiters++;
	park();
	return t->io_events;
}

void tick_slow() {
	g_budget = S.budget;
	Task *t = S.cur;
	if (!t) return;
	if (t->cancelled && !t->shield) throw Cancelled();
	if (runq_empty() && tm_empty() && S.io_waiters == 0) return; // alone: nothing else could run
	yield();
}

Handle spawn(std::function<void()> fn, int prio) {
	sync_point();
	bool custom = g_next_slot != nullptr;
	char *slot = custom ? g_next_slot : pool_alloc();
	uintptr_t top = reinterpret_cast<uintptr_t>(slot) + (custom ? g_next_bytes : S.pool.slot_bytes);
	g_next_slot = nullptr;
	uintptr_t a = (top - sizeof(Task)) & ~uintptr_t(63);
	Task *t = new (reinterpret_cast<void *>(a)) Task();
	t->fn = std::move(fn);
	t->base = t->prio = (int8_t)(prio >= 0 ? prio : S.cur ? S.cur->base : 1); // a child starts at its parent's own level, not a boosted one
	if (t->base != 1) g_prio_used = true;
	t->pooled = !custom;
	t->slot = slot;
	t->limit = slot + kGuard + kHeadroom;
	JoinState *js = new JoinState();
	js->task = t;
	t->js = js;
	t->ctx.lo = slot + kGuard;
	t->ctx.size = a - reinterpret_cast<uintptr_t>(t->ctx.lo);
#if defined(YS_CTX_UCONTEXT)
	getcontext(&t->ctx.uc);
	t->ctx.uc.uc_stack.ss_sp = t->ctx.lo;
	t->ctx.uc.uc_stack.ss_size = t->ctx.size;
	t->ctx.uc.uc_link = nullptr;
	makecontext(&t->ctx.uc, reinterpret_cast<void (*)()>(&uc_entry), 0);
	t->ctx.fresh = true;
#elif defined(__aarch64__)
	// initial frame for ys_ctx_switch (src/ctx_switch_aarch64.S, 176 bytes): x19..x28, x29, x30, d8..d15; x19 -> the argument, x20 -> the function, x30 -> ys_ctx_entry
	auto *w = reinterpret_cast<uint64_t *>((a & ~uintptr_t(15)) - 176);
	for (int i = 0; i < 22; i++) w[i] = 0;
	w[0] = reinterpret_cast<uint64_t>(t);
	w[1] = reinterpret_cast<uint64_t>(&ys_task_boot);
	w[11] = reinterpret_cast<uint64_t>(&ys_ctx_entry);
	t->ctx.sp = w;
#else
	// initial frame for ys_ctx_switch: [mxcsr|fpucw] r15 r14 r13 r12 rbx rbp ret; rsp is 16-aligned at ys_ctx_entry
	auto *w = reinterpret_cast<uint64_t *>((a & ~uintptr_t(15)) - 80);
	for (int i = 0; i < 8; i++) w[i] = 0;
	w[0] = 0x1F80u | (uint64_t(0x037F) << 32);
	w[3] = reinterpret_cast<uint64_t>(t);                // r13 -> rdi
	w[4] = reinterpret_cast<uint64_t>(&ys_task_boot);    // r12
	w[7] = reinterpret_cast<uint64_t>(&ys_ctx_entry);
	t->ctx.sp = w;
#endif
	t->anext = S.live_head;
	if (S.live_head) S.live_head->aprev = t;
	S.live_head = t;
	S.live++;
	S.st.spawned++;
	make_ready(t);
	return Handle(js);
}

void run(std::function<void()> root, char *slot, size_t bytes) {
	if (slot) {
		pool_init();
		mprotect(slot, kGuard, PROT_NONE);
		g_next_slot = slot;
		g_next_bytes = bytes;
	}
	run(std::move(root));
}
void run(std::function<void()> root) {
	if (S.running) throw std::logic_error("ys::run is not reentrant");
	S.running = true;
	S.root_done = S.draining = S.deadlock = false;
	std::exception_ptr exc;
	{
		Handle h = spawn([&] {
			try {
				root();
			} catch (...) {
				exc = std::current_exception();
			}
		});
		S.root = S.live_head; // newest task
		loop();
	}
	S.root = nullptr;
	S.running = false;
	bool dead = S.deadlock;
	size_t left = S.live;
	if (left) { // loop gave up with tasks alive: their stacks are lost, do not run again
		fprintf(stderr, "ys: %zu tasks could not be unwound\n", left);
		abort();
	}
	if (dead) throw DeadlockError("deadlock: every task is blocked and no timer or IO wait is pending");
	if (exc) std::rethrow_exception(exc);
}

Stats stats() {
	Stats s = S.st;
	s.stacks_free = S.pool.freel.size();
	s.live = S.live;
	return s;
}

// ---- handle -----------------------------------------------------------------------------------------------
Handle &Handle::operator=(Handle &&o) noexcept {
	if (this != &o) {
		this->~Handle();
		js_ = o.js_;
		o.js_ = nullptr;
	}
	return *this;
}
Handle::~Handle() {
	if (!js_) return;
	if (js_->done) report_unjoined(js_);
	js_release(js_);
}
void Handle::cancel_after(int64_t ns) {
	if (!js_ || !js_->task) return;
	Task *t = js_->task;
	if (t->has_dl) { S.dls.erase(t->dkey); t->has_dl = false; }
	if (ns <= 0) return;
	t->dkey = {now_ns() + ns, S.timer_seq++};
	S.dls[t->dkey] = t;
	t->has_dl = true;
}
bool Handle::deadline_hit() const { return js_ && (js_->task ? js_->task->deadline_hit : js_->deadline_hit); }
Task *Handle::task_ptr() const { return js_ ? js_->task : nullptr; }
bool Handle::done() const { return js_ && js_->done; }
WaitList &Handle::waiters() { return js_->waiters; }
void Handle::join() {
	if (!js_) throw std::logic_error("ys::Handle::join on an empty handle");
	need_task("join");
	check_cancel();
	while (!js_->done) block_on(js_->waiters);
	js_->observed = true;
	if (js_->exc) std::rethrow_exception(js_->exc);
}
void Handle::cancel() {
	if (js_ && js_->task) cancel_task(js_->task);
}

// ---- task-local storage -----------------------------------------------------------------------------------
int tls_register(TlsDtor d) {
	tls_dtors().push_back(d);
	return int(tls_dtors().size() - 1);
}
void *&tls_slot(int key) {
	std::vector<void *> &v = S.cur ? S.cur->tls : main_tls().v;
	if (size_t(key) >= v.size()) v.resize(size_t(key) + 1, nullptr);
	return v[size_t(key)];
}

} // namespace ys
#endif
