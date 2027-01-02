// Native task runtime: see include/ylang/task_rt.hpp. Where there are no native tasks (task_platform.hpp) this file is empty.
#ifdef __APPLE__
#define _XOPEN_SOURCE 600 // <ucontext.h> refuses to compile without it
#define _DARWIN_C_SOURCE 1 // ... and this keeps the rest of the BSD/macOS API (MAP_ANON, ...) visible
#endif
#include "task_platform.hpp"
#ifdef YS_NATIVE_TASKS
#include "task_rt.hpp"

#include <cxxabi.h>
#ifdef __APPLE__
namespace __cxxabiv1 { extern "C" void *__cxa_get_globals() noexcept; } // libc++abi exports it, the SDK header does not declare it
#endif
#include <errno.h>
#include <signal.h>
#include <time.h>
#ifdef YS_CTX_FIBER // Windows (MinGW): fibers for the tasks, WSAPoll for descriptor waits and timers, a socket pair for the worker nudge, a vectored exception handler for stack overflow
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0602
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <windows.h>
#include <io.h>
using nfds_t = ULONG;
using pollfd = WSAPOLLFD;
#define poll(fds, n, to) WSAPoll((fds), (n), (to))
#else
#include <sys/mman.h>
#include <pthread.h>
#include <unistd.h>
#endif
#ifdef YS_IO_POLL
#ifndef YS_CTX_FIBER
#include <fcntl.h>
#include <poll.h>
#endif
#else
#include <fcntl.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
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
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <thread>
#include <unordered_map>
#include <unordered_set>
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

std::atomic<bool> g_prio_used{false};
bool g_mt = false; // more than one worker is running: the scheduler lock is taken
static const ContextHooks *g_hooks = nullptr;
static bool (*g_quiesce)() = nullptr;

enum State : uint8_t { READY, RUNNING, BLOCKED, SLEEPING, IOWAIT, DONE };
// The state is written under the scheduler lock by wakers on other workers and read by the owning worker right after a switch: relaxed atomics (the ordering that matters comes from the lock).
struct AState {
	std::atomic<State> a{READY};
	operator State() const { return a.load(std::memory_order_relaxed); }
	AState &operator=(State s) { a.store(s, std::memory_order_relaxed); return *this; }
	void seq(State s) { a.store(s, std::memory_order_seq_cst); }
	bool cas(State &expect, State to) { return a.compare_exchange_strong(expect, to, std::memory_order_seq_cst); }
};

struct Ctx {
#ifdef YS_CTX_FIBER
	void *fib = nullptr; // the fiber of a task, or of a worker's scheduler (ConvertThreadToFiber)
#endif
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

#if defined(__APPLE__) && defined(__aarch64__) // 16 KB pages: mprotect rounds a 4 KB guard up to 16 KB (and refuses an unaligned slot), and the macOS unwinder needs more room than glibc's
constexpr size_t kGuard = 16384;
constexpr size_t kHeadroom = 65536;
constexpr size_t kStackDefault = 128 * 1024; // clang's arm64 frames are about twice as large: the same recursion depth as elsewhere
#else
constexpr size_t kGuard = 4096;     // lowest page of every slot: PROT_NONE when the slot is guarded
constexpr size_t kHeadroom = 16384; // software limit sits this far above the guard: raising an exception on a nearly full stack needs ~12 KB (the unwinder), glibc lazy binding ~4 KB; the slot is that much larger, the usable stack stays as set
constexpr size_t kStackDefault = 64 * 1024;
#endif
constexpr size_t kChunkSlots = 256;

} // namespace

namespace { struct Sched; }

struct JoinState {
	Task *task = nullptr;
	std::atomic<int> refs{2}; // the task and the handle
	std::atomic<bool> done{false}; // release by the finishing task, acquire by whoever looks without the lock
	bool observed = false, deadline_hit = false;
	std::exception_ptr exc;
	WaitList waiters;
};

struct Task {
	Ctx ctx; // first member: boot() receives the Task
	Task *next = nullptr, *prev = nullptr;
	Sched *home = nullptr;  // the worker that runs this task for its whole life (decided before it first runs; a task that has not started may be stolen)
	bool started = false;
	bool yielded = false;   // it gave up the worker by yield() (a preemption turn), not by waiting: while the pool is off, pick() takes such a task before an unstarted one
	bool asked = false;     // that yield() was the program's own: every task that was ready before it runs first, also one that has not started
	int64_t t_start = 0;    // several workers: when it first ran (the service time sample at its end)
	bool pinned = false;    // never stolen: a Thread.start thread's task and every task it spawns stay on the thread's own worker
	int64_t born = 0;       // several workers: when it was spawned (real clock): a task is only stolen after it waited kStealAge unstarted
	WaitList *wq = nullptr;                 // the scheduler-lock list this task waits on (changed under the scheduler lock)
	std::atomic<WaitList *> owq{nullptr};   // the ObjLock list it waits on (changed under that object's lock; a waker that claims the task may leave the entry, the task removes it when it resumes)
	Task *anext = nullptr, *aprev = nullptr; // all live tasks
	std::function<void()> fn;
	JoinState *js = nullptr;
	char *slot = nullptr, *limit = nullptr;
	std::vector<void *> tls;
	std::pair<int64_t, uint64_t> tkey{0, 0};
	int io_fd = -1;
	bool io_dup = false; // io_fd is a duplicate made for this wait
	int io_src = -1;     // the descriptor the task asked for
	uint64_t io_ticket = 0; // its key in Sched::io_wait
	uint32_t io_events = 0;
	AState state;
	std::atomic<bool> cancelled{false}; // read without the scheduler lock by tick_slow / check_cancel
	bool pooled = true;     // false: the root's own region (not returned to the pool)
	std::atomic<bool> shield{false}; // waits are not cancelled while set (cleanup): set_shield()
	std::atomic<int64_t> grace_ns{-1};
	int64_t grace_end = 0;   // under the scheduler lock
	bool grace_over = false; // the grace time ran out: the shield does not hold any more (set by the worker of the task)
	JoinState *awaits = nullptr; // pass_cancel()
	bool by_cancel = false; // cancel_task() ended the wait: only then park() throws. A task that was woken with what it waited for (a value, a lock) must use it, the cancel takes effect at its next wait
	bool timed_out = false; // block_on_until: the timer fired before a wake
	bool io_timed = false;  // wait_fd_for: the IOWAIT also has a timer entry (tkey) that whoever claims the task must remove
	bool deadline_hit = false, has_dl = false; // cancel_after: the deadline fired (the cancellation is a DeadlineError) / a deadline timer is pending
	int8_t prio = 1, base = 1;                 // 0 low, 1 normal, 2 high: the level now (after inheritance) and the task's own
	std::pair<int64_t, uint64_t> dkey{0, 0};
	void *user = nullptr;   // the context hooks' state of this task
	SpawnSite *site = nullptr; // the `spawn` that made it
	int64_t msg_run = 0;    // running time since the last measurement of its site, ...
	int msg_n = 0;          // ... and the messages received in it
	bool hot = false;       // its site is known to be worth another worker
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

struct Pool { // one per worker: free slots and the chunks this worker mapped (slots migrate between pools: a task's slot goes back to the pool of the worker that reaps it)
	size_t hot_keep = 1024;
	std::vector<char *> freel;
	size_t fresh = kChunkSlots; // used slots in the newest chunk
	char *chunk = nullptr;      // the newest chunk of this worker
};

struct TimerLess {
	bool operator()(const std::pair<int64_t, uint64_t> &a, const std::pair<int64_t, uint64_t> &b) const { return a < b; }
};

// Process-wide configuration of the pool (set before the first task) and the chunk table the SIGSEGV guard check reads: append-only, the count is atomic.
struct PoolCfg {
	size_t stack = kStackDefault, guard_slots = 20000, slot_bytes = 0;
	std::atomic<size_t> guarded{0};
	bool started = false;
};
PoolCfg PC;
constexpr size_t kMaxChunks = 16384;
Chunk g_chunks[kMaxChunks];
std::atomic<size_t> g_nchunks{0};

// One per worker: the scheduler of that worker thread. The run queues, timers and I/O waiters of the tasks pinned to it. Everything that other workers may touch
// (the queues, timers, `sleeping`, `busy`, live list) is protected by the scheduler lock when several workers run.
struct Sched {
	Ctx ctx;
	int id = 0;
	std::deque<Task *> held; // tasks of a crew (SpawnSite) that wait for the first message of a brother
	std::deque<Task *> runq; // the normal level (the only queue of a program that never uses `at`)
	std::deque<Task *> rq_lo, rq_hi;
	std::vector<Task *> lrq; // several workers: tasks woken by a task of this same worker (a hand-off between two tasks of one worker needs no lock); only this worker's thread touches it while `busy`, the scheduler loop drains it into the queues
	uint64_t decisions = 0;
	uint32_t sample = 0; // counts the tasks that start here (every 8th is timed for G.svc_ns)
	std::map<std::pair<int64_t, uint64_t>, Task *, TimerLess> dls; // cancel_after deadlines
	Task *cur = nullptr, *live_head = nullptr;
	size_t live = 0;
	std::map<std::pair<int64_t, uint64_t>, Task *, TimerLess> timers;
	uint64_t timer_seq = 1;
	int epfd = -1, tfd = -1, wfd = -1, wfd2 = -1; // wfd: where other workers nudge this one (eventfd; the read end of a pipe with YS_IO_POLL), wfd2 the write end of that pipe
	size_t io_waiters = 0;
#ifndef YS_IO_POLL
	std::unordered_set<int> io_fds; // the descriptors this worker's epoll watches for a parked task
	std::unordered_map<uint64_t, Task *> io_wait; // the parked tasks by the ticket their epoll entry carries (a pointer could outlive its task: the entry of a closed descriptor that has a duplicate cannot be removed)
	uint64_t io_tickets = 2; // 0: the timerfd, 1: the nudge
#endif
#ifdef YS_IO_POLL
	std::vector<Task *> iow; // the tasks parked in wait_fd (YS_IO_POLL: no epoll, poll(2) over this list)
#endif
	std::atomic<uint32_t> hint{0}; // bumped when another worker queues a task here: a worker that spins before it sleeps looks at it
	int64_t young_wait = 0; // set by steal(): ns until the youngest-but-closest unstarted task of another worker may be stolen (0: none seen)
	bool sleeping = false, busy = false; // idle in poll_io (a nudge is needed) / running a task
	bool spread = false;                 // want_pool: the next spawn of this worker may go to another one
	bool solo = false;                   // the worker of a Thread.start OS thread: it runs its own tasks only, never steals, nobody steals from it
	std::thread thr;                     // that thread (joined when the Sched is reused and at the end of run())
	uint64_t rng = 0;
	int64_t vclock = 0;
	uint32_t iter = 0;
	Pool pool;
	Stats st;
	char *altstack = nullptr;
	~Sched() {
#ifdef YS_CTX_FIBER
		if (wfd >= 0) closesocket((SOCKET)wfd);
		if (wfd2 >= 0) closesocket((SOCKET)wfd2);
#else
		if (epfd >= 0) close(epfd);
		if (tfd >= 0) close(tfd);
		if (wfd >= 0) close(wfd);
		if (wfd2 >= 0) close(wfd2);
#endif
		free(altstack);
	}
};

// Shared by all workers; fields other than the configuration are protected by the scheduler lock.
struct Shared {
	bool det = false, running = false, root_done = false, draining = false, deadlock = false, gave_up = false;
	int budget = 10000;
	Task *root = nullptr;
	bool hot = false; // a site whose messages are worth another worker was found (under the scheduler lock)
	std::atomic<int64_t> svc_ns{0}; // several workers: moving average of the time from a task's first run to its end (0: no task has ended yet)
	std::atomic<size_t> live{0}; // tasks alive in all workers
	int nworkers_cfg = 1, nworkers = 1;
	std::vector<Sched *> workers; // [0] is the main worker, then the pool, then the live Thread.start workers (changed under the scheduler lock); the pool is kept between runs
	int64_t io_looked = 0; // when wake_closed last looked
	size_t rr = 0;
	bool pin_children = false;    // tasks a Thread.start thread spawns stay on the thread (a program that calls C: its FFI handles must not move); otherwise pool workers steal them
	bool threads_cfg = false;     // the program uses Thread.start: it gets OS threads (and the scheduler lock is on whatever the worker count)
	std::vector<Sched *> solo_free; // finished Thread.start workers, reused (their stack pools stay)
	std::atomic<int> solos{0};      // Thread.start workers whose thread has not finished
	// The pool's threads (workers 1 .. n-1) are not started with run(): a program that is over in a few ms never pays for 11 threads. The first spawn arms a watchdog thread that starts them once
	// an unstarted task could be old enough to steal (steal age), and kick_idle() starts them earlier when it finds such a task at a preemption turn.
	bool pool_pending = false, wd_armed = false, wd_stop = false;
	int64_t first_start = 0;  // lazy: when the first task other than the root started (coarse clock)
	bool flip_now = false;    // lazy: a preemption turn found an unstarted task a steal age old: the loop starts the pool BEFORE it picks, so that task is still unstarted (stealable) when the pool exists
	bool flip_wanted = false; // lazy: a task that ended was long enough (svc_ns): the loop starts the pool when more than one task waits
	bool lazy = false; // pool_pending and the scheduler lock still off: worker 0 alone runs everything until kick_idle() finds a task worth another worker; only then g_mt turns on (flip_to_mt)
	std::vector<std::thread> pool_thr;
	std::thread wd;
	std::mutex wd_mu;
	std::condition_variable wd_cv;
};
Shared G;
Sched g_main0;
YS_TLS Sched *W = &g_main0;
// The scheduler lock: a spin lock (test-and-test-and-set, a pause between looks, a yield when the holder seems to be descheduled). Its critical sections are a few dozen instructions; with a
// futex-based std::mutex the 11 other workers of a spawn-heavy program fell asleep on it and woke each other through the kernel (800,000 futex calls for 100,000 tiny tasks).
struct SMutex {
	std::atomic<uint8_t> f{0};
	void lock() {
		for (int spins = 0;; spins++) {
			if (f.load(std::memory_order_relaxed) == 0 && f.exchange(1, std::memory_order_acquire) == 0) return;
			if (spins < 512) cpu_relax();
			else std::this_thread::yield();
		}
	}
	void unlock() { f.store(0, std::memory_order_release); }
};
SMutex g_mu;
YS_TLS bool t_held = false;
void lock_mu() { if (g_mt && !t_held) { g_mu.lock(); t_held = true; } }
void unlock_mu() { if (g_mt && t_held) { t_held = false; g_mu.unlock(); } }
struct Lk { // the scheduler lock for the scope (reentrant per thread; with one worker it only counts itself in g_vdepth, see SchedLock)
	bool took = false, virt = false;
	Lk() {
		if (g_mt) { if (!t_held) { g_mu.lock(); t_held = true; took = true; } }
		else { g_vdepth++; virt = true; }
	}
	~Lk() {
		if (took && t_held) { t_held = false; g_mu.unlock(); }
		else if (virt && --g_vdepth == 0 && g_mt) unlock_mu();
	}
	Lk(const Lk &) = delete;
	Lk &operator=(const Lk &) = delete;
};

uint64_t next_rand() {
	uint64_t z = (W->rng += 0x9E3779B97F4A7C15ull);
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
	return z ^ (z >> 31);
}

int64_t real_now() {
#ifdef YS_CTX_FIBER
	static const double per_tick = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1e9 / (double)f.QuadPart; }();
	LARGE_INTEGER c;
	QueryPerformanceCounter(&c);
	return (int64_t)((double)c.QuadPart * per_tick);
#else
	timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return int64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
#endif
}

// The age of a task (steal / pick policy, milliseconds): the kernel's coarse clock (a few ns instead of ~25, resolution 1 to 4 ms) where there is one.
int64_t coarse_now() {
#if defined(CLOCK_MONOTONIC_COARSE) && !defined(YS_CTX_FIBER)
	timespec ts;
	clock_gettime(CLOCK_MONOTONIC_COARSE, &ts);
	return int64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
#else
	return real_now();
#endif
}

// ---- stack overflow: guard page fault -> RecursionError text --------------------------------------------
StackOverflowHook g_hook = nullptr;
#ifndef YS_CTX_FIBER
struct sigaction g_old_segv, g_old_bus;
alignas(16) char g_altstack[64 * 1024];
#endif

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

#ifdef YS_CTX_FIBER
LONG WINAPI seh_overflow(EXCEPTION_POINTERS *ep) { // a fiber stack has its own guard page: running into it is STATUS_STACK_OVERFLOW
	if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_STACK_OVERFLOW) overflow(PC.stack);
	return EXCEPTION_CONTINUE_SEARCH;
}
void thread_altstack(Sched *) { ULONG g = 24 * 1024; SetThreadStackGuarantee(&g); } // room for the handler after the guard page was hit
void install_handler() {
	AddVectoredExceptionHandler(1, seh_overflow);
	thread_altstack(nullptr);
}
#else
bool in_guard(uintptr_t a) {
	size_t n = g_nchunks.load(std::memory_order_acquire);
	for (size_t i = 0; i < n; i++) {
		const Chunk &c = g_chunks[i];
		uintptr_t b = reinterpret_cast<uintptr_t>(c.base);
		if (a >= b && a < b + c.bytes) return (a - b) % PC.slot_bytes < kGuard;
	}
	return false;
}

void segv(int sig, siginfo_t *si, void *uc) {
	if (in_guard(reinterpret_cast<uintptr_t>(si->si_addr))) overflow(PC.stack);
	struct sigaction &old = sig == SIGSEGV ? g_old_segv : g_old_bus;
#ifdef __APPLE__
	if (old.sa_handler == SIG_DFL) { // diagnostics for a crash outside the guard pages (CI has no debugger on macOS)
		char m[96];
		int n = snprintf(m, sizeof m, "ys: fatal signal %d at address %p (not a task stack guard)\n", sig, si->si_addr);
		if (n > 0) { ssize_t r = write(2, m, (size_t)n); (void)r; }
	}
#endif
	if (old.sa_flags & SA_SIGINFO) {
		old.sa_sigaction(sig, si, uc);
	} else if (old.sa_handler != SIG_DFL && old.sa_handler != SIG_IGN) {
		old.sa_handler(sig);
	} else {
		signal(sig, SIG_DFL); // returning re-runs the faulting instruction with the default action
	}
}

void thread_altstack(Sched *w) { // the alternate signal stack is per thread: every worker thread needs its own for the guard-page handler
	stack_t old;
	if (sigaltstack(nullptr, &old) == 0 && (old.ss_flags & SS_DISABLE)) {
		stack_t ss{};
		if (w == &g_main0) { ss.ss_sp = g_altstack; ss.ss_size = sizeof g_altstack; }
		else { free(w->altstack); w->altstack = static_cast<char *>(malloc(64 * 1024)); ss.ss_sp = w->altstack; ss.ss_size = 64 * 1024; }
		sigaltstack(&ss, nullptr);
	}
}
void install_handler() {
	thread_altstack(&g_main0);
	struct sigaction sa{};
	sa.sa_sigaction = segv;
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGSEGV, &sa, &g_old_segv);
#ifdef __APPLE__
	sigaction(SIGBUS, &sa, &g_old_bus); // macOS reports a hit on a PROT_NONE guard page as SIGBUS
#endif
}
#endif

// ---- stack pool -----------------------------------------------------------------------------------------
void pool_init() {
	if (!PC.started) {
		PC.started = true;
		PC.slot_bytes = (PC.stack + kGuard + kHeadroom + kGuard - 1) / kGuard * kGuard; // a multiple of the guard size: every slot starts on a page boundary
		install_handler();
	}
}
#ifdef YS_CTX_FIBER
size_t g_root_stack = 0; // run(root, nullptr, bytes): the root task's fiber reserves this much (the main program's big stack)
#else
char *g_next_slot = nullptr; // run(root, slot, bytes): the root task runs on this region instead of a pooled stack
size_t g_next_bytes = 0;
char *pool_alloc() {
	Pool &p = W->pool;
	pool_init();
	if (!p.freel.empty()) {
		char *s = p.freel.back();
		p.freel.pop_back();
		return s;
	}
	if (p.fresh == kChunkSlots) {
		size_t bytes = kChunkSlots * PC.slot_bytes;
		void *m = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
		if (m == MAP_FAILED) {
			perror("ys: mmap task stacks");
			abort();
		}
#ifdef MADV_NOHUGEPAGE
		madvise(m, bytes, MADV_NOHUGEPAGE); // THP would commit 2 MB per touched stack
#endif
		size_t k = g_nchunks.load(std::memory_order_relaxed);
		if (k >= kMaxChunks) { fprintf(stderr, "ys: too many task stack chunks\n"); abort(); }
		g_chunks[k] = {static_cast<char *>(m), bytes}; // chunks are mapped by the spawning worker: one at a time under the scheduler lock, or by the one worker
		g_nchunks.store(k + 1, std::memory_order_release);
		p.chunk = static_cast<char *>(m);
		p.fresh = 0;
	}
	char *s = p.chunk + PC.slot_bytes * p.fresh++;
	if (PC.guarded.load(std::memory_order_relaxed) < PC.guard_slots && mprotect(s, kGuard, PROT_NONE) == 0) PC.guarded.fetch_add(1, std::memory_order_relaxed);
	W->st.stacks_mapped++;
	return s;
}

void pool_release(char *s) {
	Pool &p = W->pool;
#ifdef YS_ASAN
	ASAN_UNPOISON_MEMORY_REGION(s + kGuard, PC.slot_bytes - kGuard); // dead frames leave stale redzones
#endif
	// shortcut: a hot slot keeps whatever a deep task touched; trim only beyond hot_keep free slots
	if (p.freel.size() >= p.hot_keep) madvise(s + kGuard, PC.slot_bytes - kGuard, MADV_DONTNEED);
	p.freel.push_back(s);
}

#endif // !YS_CTX_FIBER

// ---- switching --------------------------------------------------------------------------------------------
#ifdef YS_CTX_UCONTEXT
thread_local Task *g_boot = nullptr; // the task whose first switch-in is under way (ucontext entry functions take no pointer)
#endif
void do_switch(Ctx &from, Ctx &to, bool dead = false) {
	EhGlobals saved = *eh(); // __cxa globals are per thread, not per task: a yield inside a catch block must not leak
	int e = errno;
	void *to_sp = to.sp;
#ifdef YS_ASAN
	__sanitizer_start_switch_fiber(dead ? nullptr : &from.fake, to.lo, to.size);
#endif
#ifdef YS_CTX_FIBER
	(void)to_sp;
	SwitchToFiber(to.fib);
#elif defined(YS_CTX_UCONTEXT)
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

void nudge(Sched *w) { // tell a worker that something changed for it (a task queued, the end of the program): it leaves its spin or its sleep in poll_io (the scheduler lock is held)
	w->hint.fetch_add(1, std::memory_order_relaxed);
	if (!w->sleeping) return;
#ifdef YS_CTX_FIBER
	char c = 1;
	int r = send((SOCKET)w->wfd2, &c, 1, 0);
#elif defined(YS_IO_POLL)
	char c = 1;
	ssize_t r = write(w->wfd2, &c, 1);
#else
	uint64_t one = 1;
	ssize_t r = write(w->wfd, &one, sizeof one);
#endif
	(void)r;
}
void nudge_all() { for (Sched *w : G.workers) if (w != W) nudge(w); }
// The task runs on its home worker (the one that first runs it); a wake from another worker queues it there and nudges that worker.
void queue_push(Sched *h, Task *t) {
	if (!g_prio_used.load(std::memory_order_relaxed)) h->runq.push_back(t);
	else (t->prio == 1 ? h->runq : t->prio == 2 ? h->rq_hi : h->rq_lo).push_back(t);
}
// The caller holds the scheduler lock, or (several workers, home == W) runs on the home worker's own thread: then the task goes to the worker's private list, no lock needed.
void make_ready(Task *t) {
	t->state = READY;
	Sched *h = t->home;
	if (g_mt && h == W) { h->lrq.push_back(t); return; }
	queue_push(h, t);
	if (h != W) nudge(h);
}
void drain_lrq() { // the scheduler lock is held, on the worker's own thread
	if (W->lrq.empty()) return;
	for (Task *t : W->lrq) queue_push(W, t);
	W->lrq.clear();
}
bool sq_shared_empty(Sched *s) { return s->held.empty() && s->runq.empty() && s->rq_lo.empty() && s->rq_hi.empty(); } // the queues under the scheduler lock (what other workers may look at)
bool sq_empty(Sched *s) { return s->lrq.empty() && sq_shared_empty(s); } // plus the private list: only of a worker that is not running (all_quiet)
bool runq_empty() { return W->lrq.empty() && W->runq.empty() && (!g_prio_used.load(std::memory_order_relaxed) || (W->rq_lo.empty() && W->rq_hi.empty())); }
bool tm_empty() { return W->timers.empty() && W->dls.empty(); }
bool tm_empty_of(Sched *s) { return s->timers.empty() && s->dls.empty(); }
int64_t tm_next() { // the earliest wait timer or deadline (not empty)
	if (W->dls.empty()) return W->timers.begin()->first.first;
	if (W->timers.empty()) return W->dls.begin()->first.first;
	return std::min(W->timers.begin()->first.first, W->dls.begin()->first.first);
}

void wl_push(WaitList &wl, Task *t) {
	t->next = nullptr;
	t->prev = wl.tail;
	(wl.tail ? wl.tail->next : wl.head) = t;
	wl.tail = t;
	if (wl.olk) t->owq.store(&wl, std::memory_order_relaxed);
	else t->wq = &wl;
}
void wl_remove(WaitList &wl, Task *t) {
	(t->prev ? t->prev->next : wl.head) = t->next;
	(t->next ? t->next->prev : wl.tail) = t->prev;
	t->next = t->prev = nullptr;
}
void wl_unlink(Task *t) { // a scheduler-lock list (the lock is held)
	wl_remove(*t->wq, t);
	t->wq = nullptr;
}
void wl_unlink_o(Task *t, WaitList &wl) { // an ObjLock list (the lock is held)
	wl_remove(wl, t);
	t->owq.store(nullptr, std::memory_order_relaxed);
}

bool cut(const Task *t) { return t->cancelled.load(std::memory_order_relaxed) && (!t->shield.load(std::memory_order_relaxed) || t->grace_over); } // its waits are over
// The one who changes a parked task's state from blocked to READY owns its wake-up: a waker, a timer, a cancel and the deadlock search can all try at once, one wins.
bool claim(Task *t, State &was) {
	State s = t->state.a.load(std::memory_order_acquire);
	while (s == BLOCKED || s == SLEEPING || s == IOWAIT)
		if (t->state.cas(s, READY)) { was = s; return true; }
	return false;
}
#ifndef YS_IO_POLL
// The wait of `t` on its descriptor is over. `del`: no event ended it, the epoll entry is still armed (after an event a one-shot entry is off, the next wait switches it on again).
void io_unwatch(Sched *h, Task *t, bool del) {
	h->io_wait.erase(t->io_ticket);
	if (t->io_dup) {
		close(t->io_fd); // which also removes its epoll entry
		t->io_dup = false;
		return;
	}
	h->io_fds.erase(t->io_fd);
	if (del) epoll_ctl(h->epfd, EPOLL_CTL_DEL, t->io_fd, nullptr);
}
#endif
// The winner of claim() takes the task out of the timers / the poller and queues it (the scheduler lock is held, or: was == BLOCKED and the task is of this worker).
void finish_wake(Task *t, State was) {
	Sched *h = t->home;
	if (was == SLEEPING) h->timers.erase(t->tkey);
	if (was == IOWAIT) {
#ifdef YS_IO_POLL
		h->iow.erase(std::remove(h->iow.begin(), h->iow.end(), t), h->iow.end());
#else
		io_unwatch(h, t, true);
#endif
		h->io_waiters--;
		if (t->io_timed) h->timers.erase(t->tkey);
	}
	make_ready(t);
}

// Pull a parked task out of whatever it waits on and make it runnable (the scheduler lock is held).
void wake(Task *t, bool by_cancel = false) {
	State was;
	if (!claim(t, was)) return;
	t->by_cancel = by_cancel;
	if (t->wq) wl_unlink(t); // a task on an ObjLock list stays there: it takes itself off when it resumes
	finish_wake(t, was);
}

// Switch to the scheduler. The scheduler lock (and the ObjLocks, if any) are dropped for the switch and taken again when the task resumes (the ObjLocks first, then the scheduler lock).
// Dropping them before the switch completes is safe: only this worker can run the task, and it is still busy switching.
void park(const ObjLocks *ls = nullptr) {
	Task *t = W->cur;
	const bool had = t_held, mt0 = g_mt;
	const int vd = g_vdepth;
	if (had) unlock_mu();
	if (ls) for (size_t i = ls->n; i-- > 0;) ls->v[i]->unlock();
	do_switch(t->ctx, W->ctx);
	g_vdepth = vd;
	if (ls) {
		for (size_t i = 0; i < ls->n; i++) ls->v[i]->lock();
		if (WaitList *o = t->owq.load(std::memory_order_relaxed)) wl_unlink_o(t, *o); // woken by something that did not take it off its list (cancel, timer, deadlock)
	}
	if (had || (!mt0 && g_mt && vd > 0)) lock_mu(); // the pool started while this task was parked inside scopes that took no lock: it holds the lock now, the last of them lets it go
	if (t->by_cancel) {
		t->by_cancel = false;
		if (cut(t)) throw Cancelled();
	}
}

Task *need_task(const char *what) {
	if (!W->cur) throw std::logic_error(std::string("ys::") + what + " outside a task");
	return W->cur;
}

// ---- timers and IO ----------------------------------------------------------------------------------------
#ifdef YS_IO_POLL
#ifdef YS_CTX_FIBER
void ensure_epoll() { // the nudge is a connected pair of loopback TCP sockets (WSAPoll waits on sockets only)
	if (W->wfd >= 0) return;
	static std::once_flag once;
	std::call_once(once, [] { WSADATA d; WSAStartup(MAKEWORD(2, 2), &d); });
	SOCKET ls = socket(AF_INET, SOCK_STREAM, 0), a = socket(AF_INET, SOCK_STREAM, 0);
	sockaddr_in sa{};
	sa.sin_family = AF_INET;
	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	int len = sizeof sa;
	if (ls == INVALID_SOCKET || a == INVALID_SOCKET || bind(ls, (sockaddr *)&sa, sizeof sa) != 0 || listen(ls, 1) != 0 || getsockname(ls, (sockaddr *)&sa, &len) != 0 ||
		 connect(a, (sockaddr *)&sa, sizeof sa) != 0) { fprintf(stderr, "ys: cannot make the worker wake-up sockets\n"); abort(); }
	SOCKET b = accept(ls, nullptr, nullptr);
	closesocket(ls);
	u_long nb = 1;
	ioctlsocket(a, FIONBIO, &nb);
	ioctlsocket(b, FIONBIO, &nb);
	BOOL nd = TRUE;
	setsockopt(a, IPPROTO_TCP, 1 /* TCP_NODELAY */, (const char *)&nd, sizeof nd);
	W->wfd = (int)b;  // read end
	W->wfd2 = (int)a; // write end
}
#else
void ensure_epoll() { // only the nudge pipe
	if (W->wfd >= 0) return;
	int fds[2];
	if (pipe(fds) != 0) { perror("ys: pipe"); abort(); }
	for (int i = 0; i < 2; i++) { fcntl(fds[i], F_SETFL, O_NONBLOCK); fcntl(fds[i], F_SETFD, FD_CLOEXEC); }
	W->wfd = fds[0];
	W->wfd2 = fds[1];
}
#endif
#else
void ensure_epoll() {
	if (W->epfd >= 0) return;
	W->epfd = epoll_create1(EPOLL_CLOEXEC);
	W->wfd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	epoll_event we{};
	we.events = EPOLLIN;
	we.data.u64 = 1; // the nudge
	epoll_ctl(W->epfd, EPOLL_CTL_ADD, W->wfd, &we);
	W->tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
	epoll_event ev{};
	ev.events = EPOLLIN;
	ev.data.u64 = 0; // the timerfd
	epoll_ctl(W->epfd, EPOLL_CTL_ADD, W->tfd, &ev);
}
#endif

void cancel_task(Task *t);
void fire_timers() {
	int64_t n = G.det ? W->vclock : real_now();
	while (!W->dls.empty() && W->dls.begin()->first.first <= n) { // a deadline cancels its task (as Handle::cancel, but the error is a DeadlineError)
		Task *t = W->dls.begin()->second;
		W->dls.erase(W->dls.begin());
		t->has_dl = false;
		if (t->cancelled.load(std::memory_order_relaxed)) { // not a deadline: the grace time of its cleanup is over
			t->grace_over = true;
			wake(t, true);
			continue;
		}
		t->deadline_hit = true;
		cancel_task(t);
	}
	while (!W->timers.empty() && W->timers.begin()->first.first <= n) {
		Task *t = W->timers.begin()->second;
		W->timers.erase(W->timers.begin());
		State was;
		if (!claim(t, was)) continue; // a wake or a cancel got it first (its winner erased the entry, or does as soon as it has the lock)
		if (t->wq) wl_unlink(t); // block_on_until on a scheduler-lock list: the timer wins
		if (was == IOWAIT) { // wait_fd_for ran out of time: the descriptor is no longer watched
#ifdef YS_IO_POLL
			W->iow.erase(std::remove(W->iow.begin(), W->iow.end(), t), W->iow.end());
#else
			io_unwatch(W, t, true);
#endif
			W->io_waiters--;
			t->io_events = 0;
		}
		t->timed_out = true;
		make_ready(t);            // (an ObjLock list entry is removed by the task itself when it resumes)
	}
}

#ifdef YS_IO_POLL
// `drop`: the scheduler lock is held on entry; it is given back while the call waits and taken again before anything is queued (a wait with no lock must not touch the queues)
void poll_io(int timeout_ms, bool drop = false) {
	ensure_epoll();
	std::vector<Task *> snap = W->iow; // a task may be woken by another worker while the lock is off: the tasks are looked at again (claim) when it is back
	std::vector<pollfd> fds(snap.size() + 1);
	fds[snap.size()].fd = (decltype(fds[0].fd))W->wfd;
	fds[snap.size()].events = POLLIN;
	fds[snap.size()].revents = 0;
	for (size_t i = 0; i < snap.size(); i++) {
		fds[i].fd = (decltype(fds[i].fd))snap[i]->io_fd;
		fds[i].events = (short)(((snap[i]->io_events & 1u) ? POLLIN : 0) | ((snap[i]->io_events & 4u) ? POLLOUT : 0)); // the numbers are the epoll ones: 1 in, 4 out
		fds[i].revents = 0;
	}
	int n;
	if (drop) unlock_mu();
	do n = poll(fds.data(), (nfds_t)fds.size(), timeout_ms); while (n < 0 && errno == EINTR);
	if (drop) lock_mu();
	if (n <= 0) return;
#ifdef YS_CTX_FIBER
	if (fds[snap.size()].revents) { char b[64]; while (recv((SOCKET)W->wfd, b, sizeof b, 0) > 0) {} }
#else
	if (fds[snap.size()].revents) { char b[64]; while (read(W->wfd, b, sizeof b) > 0) {} }
#endif
	for (size_t i = 0; i < snap.size(); i++) {
		if (!fds[i].revents) continue;
		Task *t = snap[i];
		State was;
		if (!claim(t, was)) continue; // woken (cancelled) meanwhile: its winner took it off the list
		t->io_events = (uint32_t)(((fds[i].revents & POLLIN) ? 1u : 0u) | ((fds[i].revents & POLLOUT) ? 4u : 0u) | ((fds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) ? 8u | 16u : 0u));
		finish_wake(t, was);
	}
}
#else
void poll_io(int timeout_ms, bool drop = false) { // drop: see the poll(2) variant
	epoll_event evs[32];
	int n;
	if (drop) unlock_mu();
	do n = epoll_wait(W->epfd, evs, 32, timeout_ms); while (n < 0 && errno == EINTR);
	if (drop) lock_mu();
	for (int i = 0; i < n; i++) {
		if (evs[i].data.u64 == 0) {
			uint64_t x;
			ssize_t r = read(W->tfd, &x, sizeof x);
			(void)r;
			continue;
		}
		if (evs[i].data.u64 == 1) {
			uint64_t x;
			ssize_t r = read(W->wfd, &x, sizeof x);
			(void)r;
			continue;
		}
		auto it = W->io_wait.find(evs[i].data.u64);
		if (it == W->io_wait.end()) continue; // that wait is over
		Task *t = it->second;
		State was;
		if (!claim(t, was)) continue; // woken (cancelled) while the lock was off
		t->io_events = evs[i].events;
		io_unwatch(W, t, false);
		W->io_waiters--;
		if (t->io_timed) W->timers.erase(t->tkey);
		make_ready(t);
	}
}
#endif

// Non-blocking look at timers and IO.
void poll_now() {
	if (!tm_empty()) fire_timers();
	if (W->io_waiters) poll_io(0);
}

#ifndef YS_IO_POLL
// epoll forgets a descriptor that is closed without a word, and its waiter would sleep for ever; poll(2), which the VM uses, answers at once. So a worker with nothing left to run looks at
// the descriptors of all parked tasks, at most ten times a second. Returns when the next look is due (0: none is; only a task that ran can have closed something).
int64_t wake_closed() {
	bool any = false;
	for (Sched *h : G.workers) any = any || !h->io_wait.empty();
	if (!any) return 0;
	const int64_t now = real_now();
	if (!G.det && G.io_looked && now - G.io_looked < 100000000) return G.io_looked + 100000000;
	G.io_looked = now;
	std::vector<Task *> gone;
	for (Sched *h : G.workers) for (auto &kv : h->io_wait) if (fcntl(kv.second->io_src, F_GETFD) < 0 && errno == EBADF) gone.push_back(kv.second);
	for (Task *t : gone) {
		State was;
		if (!claim(t, was)) continue;
		t->io_events = EPOLLERR | EPOLLHUP;
		finish_wake(t, was);
	}
	return 0;
}
#endif

// Nothing is runnable: wait for the earliest timer or an IO event.
void idle_wait() {
	if (G.det) {
		if (W->io_waiters) {
			poll_io(0);
#ifndef YS_IO_POLL
			wake_closed();
#endif
			if (!runq_empty()) return;
		}
		if (!tm_empty()) {
			W->vclock = std::max(W->vclock, tm_next()); // virtual clock: jump, never sleep
			fire_timers();
			return;
		}
		poll_io(-1);
		return;
	}
	// Sleep: the scheduler lock is dropped while this worker waits; `sleeping` (set under the lock) tells a waker that a nudge is needed, so a task queued for this
	// worker after the emptiness check that led here is not missed (the nudge makes the wait return at once).
	ensure_epoll();
#ifdef YS_IO_POLL
	int to = -1;
	if (!tm_empty()) to = (int)std::min<int64_t>(std::max<int64_t>((tm_next() - real_now() + 999999) / 1000000, 0), 1 << 30); // rounded up: never wake early
	W->sleeping = true;
	poll_io(to, true);
	W->sleeping = false;
	fire_timers();
#else
	const int64_t look = wake_closed();
	if (!runq_empty()) return;
	itimerspec its{};
	if (!tm_empty() || look) {
		int64_t w = std::max<int64_t>(tm_empty() ? look : look ? std::min(look, tm_next()) : tm_next(), 1);
		its.it_value.tv_sec = w / 1000000000;
		its.it_value.tv_nsec = w % 1000000000;
	}
	timerfd_settime(W->tfd, TFD_TIMER_ABSTIME, &its, nullptr);
	W->sleeping = true;
	poll_io(-1, true);
	W->sleeping = false;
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
int refs_dec(JoinState *js) { // one worker: no other thread can touch the count, a plain decrement
	if (!g_mt) { int v = js->refs.load(std::memory_order_relaxed) - 1; js->refs.store(v, std::memory_order_relaxed); return v + 1; }
	return js->refs.fetch_sub(1, std::memory_order_acq_rel);
}
void js_release(JoinState *js) {
	if (refs_dec(js) == 1) delete js;
}
void live_add(int d) {
	if (!g_mt) { G.live.store(G.live.load(std::memory_order_relaxed) + d, std::memory_order_relaxed); return; }
	G.live.fetch_add(d, std::memory_order_acq_rel);
}

int64_t steal_min_ns();
void ys_task_boot(Task *t) {
#ifdef YS_ASAN
	const void *bo;
	size_t sz;
	__sanitizer_finish_switch_fiber(nullptr, &bo, &sz); // the scheduler's stack, learned from the first switch
	W->ctx.lo = static_cast<char *>(const_cast<void *>(bo));
	W->ctx.size = sz;
#endif
	*eh() = EhGlobals{nullptr, 0};
	try {
		t->fn();
	} catch (...) {
		t->js->exc = std::current_exception();
	}
	t->fn = nullptr; // closure state dies on the task's own stack
	lock_mu(); // the scheduler lock for the bookkeeping below; dropped before the last switch (this task never returns)
	if (t->has_dl) { W->dls.erase(t->dkey); t->has_dl = false; }
	for (size_t i = 0; i < t->tls.size(); i++)
		if (t->tls[i]) {
			void *p = t->tls[i];
			t->tls[i] = nullptr;
			tls_destroy(int(i), p);
		}
	JoinState *js = t->js;
	js->deadline_hit = t->deadline_hit;
	if ((g_mt || G.lazy) && t->t_start) { // service time of the tasks that end: thieves leave tiny tasks where they are (steal_worth_it)
		const int64_t sample = real_now() - t->t_start, old = G.svc_ns.load(std::memory_order_relaxed);
		const int64_t now_svc = old ? (old * 7 + sample) / 8 : sample;
		G.svc_ns.store(now_svc, std::memory_order_relaxed);
		if (G.lazy && now_svc >= steal_min_ns()) G.flip_wanted = true;
	}
	js->task = nullptr;
	if (js->refs.load(std::memory_order_acquire) == 1) report_unjoined(js);
	js->done.store(true, std::memory_order_release);
	wake_all(js->waiters);
	if (t == G.root) { G.root_done = true; if (g_mt) nudge_all(); }
	js_release(js);
	(t->aprev ? t->aprev->anext : W->live_head) = t->anext;
	if (t->anext) t->anext->aprev = t->aprev;
	W->live--;
	live_add(-1);
	if (G.live.load(std::memory_order_relaxed) == 0 && g_mt) nudge_all(); // the last task: every worker leaves its loop
	t->state = DONE;
	unlock_mu();
	do_switch(t->ctx, W->ctx, true);
	abort();
}

#ifdef YS_CTX_UCONTEXT
void uc_entry() { ys_task_boot(g_boot); }
#endif
#ifdef YS_CTX_FIBER
void CALLBACK fiber_entry(void *p) {
	Task *t = static_cast<Task *>(p);
	char here;
	t->limit = &here - PC.stack; // the usable stack as set; the fiber reserved kHeadroom and more below it for the unwinder
	SwitchToFiber(W->ctx.fib);   // priming: the scheduler needs t->limit before the first real switch-in (the context hooks read it); it resumes this fiber for real next
	g_stack_limit = t->limit;
	ys_task_boot(t);
}
#endif

void reap(Task *t) {
#ifdef YS_CTX_FIBER
	void *fib = t->ctx.fib;
	t->~Task();
	::operator delete(t, std::align_val_t(64)); // matches the aligned new in spawn: on Windows plain free() of an _aligned_malloc block corrupts the heap
	DeleteFiber(fib); // the task finished on its fiber; this runs on the scheduler's
#else
	char *slot = t->slot;
	bool pooled = t->pooled;
	t->~Task();
	if (pooled) pool_release(slot);
#endif
}

// The task is cancelled and cleans up: a timer (its deadline timer, of no other use now) ends the grace time. The scheduler lock is held.
void grace_begin(Task *t) {
	Sched *h = t->home;
	if (t->has_dl) h->dls.erase(t->dkey);
	if (!t->grace_end) t->grace_end = now_ns() + t->grace_ns.load(std::memory_order_relaxed);
	t->dkey = {t->grace_end, h->timer_seq++};
	h->dls[t->dkey] = t;
	t->has_dl = true;
	if (h != W) nudge(h); // its timer wait must be recomputed
}
void cancel_task(Task *t) {
	const bool first = !t->cancelled.exchange(true, std::memory_order_seq_cst); // pairs with the seq_cst state store + cancelled load of a task that is about to park (block_on_ols)
	if (!t->shield) wake(t, true);
	else if (first) { // a task that is cleaning up keeps its wait
		if (t->grace_ns.load(std::memory_order_relaxed) >= 0) grace_begin(t);
		if (Task *c = t->awaits ? t->awaits->task : nullptr) {
			cancel_task(c);
			if (c->home != W) nudge(c->home);
		}
	}
}

void cancel_all() {
	// Tasks that run now may spawn or finish, so collect first.
	std::vector<Task *> all;
	for (Sched *w : G.workers)
		for (Task *t = w->live_head; t; t = t->anext) all.push_back(t);
	for (Task *t : all) cancel_task(t);
}

int64_t steal_age_ns();
int64_t local_age_ns() { // how long a task that has not started waits on its own worker while that worker has a started task to run (YS_LOCAL_US overrides)
	static const int64_t v = [] { const char *e = std::getenv("YS_LOCAL_US"); return (e ? std::atoll(e) : 2000000) * 1000; }();
	return v;
}
void spread_site(SpawnSite *s);
// The pool is off and the tasks that ended were shorter than a hand-off: pick() runs the queue in order (a batch of tiny tasks is not held back for thieves that will not come).
bool tasks_known_tiny() {
	const int64_t svc = G.svc_ns.load(std::memory_order_relaxed);
	return svc != 0 && svc < steal_min_ns();
}
// Pool off, at a preemption turn: should the pool start? An unstarted task waited a steal age at the front, and the tasks that ended outlast a hand-off or none has ended in a steal age
// since the first one started (CPU-bound tasks that are still running).
bool lazy_wants_pool() {
	if (W->runq.empty()) return false;
	Task *f = W->runq.front();
	if (f->started) return false;
	const int64_t now = coarse_now();
	if (now - f->born < steal_age_ns()) return false;
	const int64_t svc = G.svc_ns.load(std::memory_order_relaxed);
	return svc ? svc >= steal_min_ns() : G.first_start && now - G.first_start >= steal_age_ns();
}
// Pool off, at a pick: does the unstarted `f` wait, while the task that just gave its turn away goes on? Once a task has run, until the pool is there (lazy_due sees the moment at a later pick; asked for the
// time here too, the clock could go on between the two, `f` started on this worker, and two long tasks shared one worker to their end).
bool lazy_waits(const Task *f, bool normal) { return (normal && G.first_start) || coarse_now() - f->born < steal_age_ns(); }
// Has the moment come (also when no preemption turn saw it)?
bool lazy_due() { return W->runq.size() > 1 && W->runq.back()->started && W->runq.back()->yielded && !W->runq.back()->asked && lazy_wants_pool(); }
void release_held();
// At a preemption turn: held tasks a steal age old (the first message of their brother takes that long) are for other workers.
void look_held() {
	if (W->held.empty() || coarse_now() - W->held.front()->born < steal_age_ns()) return;
	SpawnSite *s = W->held.front()->site;
	int64_t none = 0;
	s->msg_ns.compare_exchange_strong(none, steal_age_ns(), std::memory_order_relaxed);
	spread_site(s);
}
// The held tasks go back to the queue (lock held). `old`: they wait for another worker, see steal().
void release_held() {
	for (Task *t : W->held) queue_push(W, t);
	W->held.clear();
}
Task *pick_any();
Task *pick() {
	for (;;) {
		Task *t = pick_any();
		if (t->started || !t->site || !t->site->crew || t->pinned || t->has_dl || !(g_mt || G.lazy) || G.det || W->solo) return t;
		if (t->site->began.load(std::memory_order_relaxed) == 0 || t->site->seen.load(std::memory_order_relaxed) > 0) return t;
		W->held.push_back(t);
		if (runq_empty()) { // nothing else can run here
			release_held();
			return pick_any();
		}
	}
}
Task *pick_any() {
	drain_lrq();
	std::deque<Task *> *q = &W->runq;
	if (g_prio_used) { // high before normal before low; every 61st decision takes from the lowest non-empty level, so nothing starves
		std::deque<Task *> *qs[3] = {&W->rq_lo, &W->runq, &W->rq_hi};
		int lvl = -1;
		if (++W->decisions % 61 == 0)
			for (int i = 0; i < 3 && lvl < 0; i++) if (!qs[i]->empty()) lvl = i;
		for (int i = 2; i >= 0 && lvl < 0; i--) if (!qs[i]->empty()) lvl = i;
		q = qs[lvl]; // NOLINT(clang-analyzer-core.uninitialized.Assign): the caller has seen a ready task, so one level is not empty
	}
	size_t n = q->size();
	if (G.det && n > 1) std::swap((*q)[next_rand() % n], (*q)[0]);
	if ((g_mt || G.lazy) && n > 1 && !q->front()->started && !q->front()->has_dl && q->back()->started && !q->back()->asked && (!G.lazy || (q->back()->yielded && !tasks_known_tiny() && lazy_waits(q->front(), q == &W->runq))) && coarse_now() - q->front()->born < local_age_ns()) {
		// several workers: a task that has not started yet waits a few milliseconds for an idle worker to take it (steal()); this worker goes on with a started one meanwhile.
		// Without that, the worker that spawned a batch starts all of it itself, one task per preemption turn, and the tasks stay pinned to it.
		Task *b = q->back(); // the task that just yielded or was woken sits at the back
		q->pop_back();
		return b;
	}
	Task *t = q->front();
	q->pop_front();
	return t;
}

// Work stealing (a worker with nothing to run): only a task that has not started can move (it has touched no thread-local state yet); the highest level first.
// A task with a pending deadline stays (the deadline is in its home's map).
int64_t steal_age_ns() { // how long a task waits unstarted on its worker before another worker may take it (YS_STEAL_US overrides)
	static const int64_t v = [] { const char *e = std::getenv("YS_STEAL_US"); return (e ? std::atoll(e) : 10000) * 1000; }();
	return v;
}
void move_to_this_worker(Sched *v, Task *t) { // t leaves the live list of v for ours (the lock is held)
	(t->aprev ? t->aprev->anext : v->live_head) = t->anext;
	if (t->anext) t->anext->aprev = t->aprev;
	v->live--;
	t->aprev = nullptr;
	t->anext = W->live_head;
	if (W->live_head) W->live_head->aprev = t;
	W->live_head = t;
	W->live++;
	t->home = W;
}
// Takes a batch: the oldest tasks of the victim's queue that waited long enough, up to `kBatch` and at most half of those, the first is returned to run and the others join this worker's queue
// (a thief that took one tiny task per lock hold would fight the spawner for the lock; scanning from the front finds the old tasks, the back holds the youngest).
// A task that has not started is only worth another worker when tasks of this program run longer than a hand-off costs: the moving average of the tasks that ended (`svc_ns`) must be
// above YS_STEAL_MIN_US (default 50 us), or no task has ended yet. 100,000 tiny tasks spawned in a loop are all "old" after 10 ms because their spawner is busy spawning, and twelve thieves
// that fought it for the scheduler lock ran them slower than the spawner alone.
int64_t steal_min_ns() { // YS_STEAL_MIN_US: the shortest average service time for which another worker pays
	static const int64_t v = [] { const char *e = std::getenv("YS_STEAL_MIN_US"); return (e ? std::atoll(e) : 50) * 1000; }();
	return v;
}
bool site_long(const SpawnSite *s) { return s->msg_ns.load(std::memory_order_relaxed) >= steal_min_ns(); }
bool steal_worth_it() {
	const int64_t min_svc = steal_min_ns();
	const int64_t svc = G.svc_ns.load(std::memory_order_relaxed);
	return svc == 0 || svc >= min_svc;
}
Task *steal() {
	const bool worth = steal_worth_it();
	if (!worth && !G.hot) return nullptr;
	constexpr size_t kBatch = 32, kScan = 256;
	const size_t n = G.workers.size();
	const int64_t now = coarse_now(), age = steal_age_ns();
	W->young_wait = 0;
	for (size_t k = 1; k < n; k++) {
		Sched *v = G.workers[(size_t(W->id) + k) % n];
		std::deque<Task *> *qs[3] = {&v->rq_hi, &v->runq, &v->rq_lo};
		for (auto *q : qs) {
			std::vector<size_t> pick_at;
			size_t eligible = 0;
			for (size_t i = 0; i < q->size() && i < kScan; i++) {
				Task *t = (*q)[i];
				if (t->started || t->pinned || t->has_dl || t->state != READY || t == G.root || (!worth && !t->hot)) continue; // the root stays on worker 0 (the main thread, its big stack)
				if (now - t->born < age) { // too young: tiny tasks finish where they were spawned (a hand-off costs more than they run); this worker looks again when it is old enough
					const int64_t rest = age - (now - t->born);
					if (!W->young_wait || rest < W->young_wait) W->young_wait = rest;
					continue;
				}
				eligible++;
				pick_at.push_back(i);
			}
			if (pick_at.empty()) continue;
			const size_t take = (*q)[pick_at[0]]->hot ? 1 : std::min(kBatch, (eligible + 1) / 2); // long-lived tasks: one for each worker
			pick_at.resize(take);
			std::vector<Task *> got;
			for (size_t i = pick_at.size(); i-- > 0;) { // from the back: the indices stay valid
				got.push_back((*q)[pick_at[i]]);
				q->erase(q->begin() + (std::ptrdiff_t)pick_at[i]);
			}
			std::reverse(got.begin(), got.end()); // oldest first
			for (Task *t : got) move_to_this_worker(v, t);
			for (size_t i = 1; i < got.size(); i++) queue_push(W, got[i]);
			if (!q->empty() || !sq_shared_empty(v)) // more waits there: pass the news on, one more sleeping worker comes to look
				for (Sched *o : G.workers)
					if (o != W && !o->busy && !o->solo) { nudge(o); break; }
			return got[0];
		}
	}
	return nullptr;
}

// The running worker has a task that waited unstarted for steal_age_ns() at the front of its queue: wake an idle worker to take it (lock held). Called at a preemption turn and before a switch-in,
// so a worker that is busy with one task still hands out the rest of a batch; a batch of tiny tasks finishes before it is old enough.
void start_pool_threads();
void arm_watchdog();
void kick_idle() {
	if (W->runq.empty() || !steal_worth_it()) return;
	Task *f = W->runq.front();
	if (f->started || coarse_now() - f->born < steal_age_ns()) return;
	if (G.pool_pending) { start_pool_threads(); return; } // the new workers look for work as soon as they run
	for (Sched *o : G.workers)
		if (o != W && !o->busy && !o->solo) { nudge(o); return; }
}

// A task of `s` spent more on each message than a hand-off costs (lock held): its brothers that wait unstarted on this worker go to the others now, not after the steal age, when this worker has started them all.
void spread_site(SpawnSite *s) {
	int n = 0;
	release_held();
	const int64_t old = coarse_now() - steal_age_ns();
	for (auto *q : {&W->rq_hi, &W->runq, &W->rq_lo})
		for (Task *t : *q)
			if (!t->started && t->site == s && !t->hot && !t->pinned) { t->hot = true; t->born = std::min(t->born, old); n++; }
	if (!n) return;
	G.hot = true;
	if (G.lazy) { G.flip_now = G.flip_wanted = true; return; } // the loop starts the pool before its next pick
	if (G.pool_pending) { start_pool_threads(); return; }
	for (Sched *o : G.workers)
		if (n > 0 && o != W && !o->busy && !o->solo) { nudge(o); n--; }
}
constexpr int kSiteSlices = 64; // then the average stands
void measure_site(SpawnSite *s, int64_t ns, int msgs) {
	const int64_t per = std::max<int64_t>(1, ns / msgs), was = s->msg_ns.load(std::memory_order_relaxed);
	s->msg_ns.store(was ? (was * 3 + per) / 4 : per, std::memory_order_relaxed);
	s->seen.fetch_add(1, std::memory_order_relaxed);
}

// Every worker has nothing queued, no timer, no deadline, no I/O waiter and runs no task (the caller is the worker that just ran dry).
bool all_quiet() {
	for (Sched *w : G.workers) {
		if (w != W && w->busy) return false; // first: a running worker owns its private list
		if (!sq_empty(w) || !tm_empty_of(w) || w->io_waiters) return false;
	}
	return true;
}

void loop() {
	Sched *const w = W; // a worker thread never changes: the tasks pinned to it do not either
#ifdef YS_CTX_FIBER
	w->ctx.fib = IsThreadAFiber() ? GetCurrentFiber() : ConvertThreadToFiber(nullptr); // the scheduler's own fiber: tasks switch back to it
#endif
	Task *last = nullptr;
	SpawnSite *spread = nullptr;
	for (;;) {
		if (last) { // the task that just switched out: reap it before the next decision (only this worker touches a finished task)
			if (last->state == DONE) reap(last);
			last = nullptr;
		}
		lock_mu();
		w->busy = false;
		if (spread) { spread_site(spread); spread = nullptr; }
		else if (!w->held.empty() && w->held.front()->site->seen.load(std::memory_order_relaxed)) release_held(); // the messages are small: the crew stays here
		if (G.live.load(std::memory_order_acquire) == 0 || G.gave_up || (w->solo && w->live == 0)) { unlock_mu(); return; }
		if (G.root_done && !G.draining) {
			G.draining = true;
			cancel_all();
			if (g_mt) nudge_all();
		}
		Task *t = nullptr;
		if (!w->held.empty() && runq_empty()) { // nothing else can run: the held tasks start after all
			poll_now();
			if (runq_empty()) release_held();
		}
		if (runq_empty()) {
			poll_now();
			if (runq_empty() && g_mt && !w->solo) t = steal();
			if (!t && runq_empty()) {
				if (all_quiet()) {
					if (g_quiesce && !G.draining && g_quiesce()) { unlock_mu(); continue; } // the host woke a task with a DeadlockError
					if (G.deadlock) { G.gave_up = true; if (g_mt) nudge_all(); unlock_mu(); return; } // cancelled tasks blocked again: give up rather than spin
					G.deadlock = true;
					cancel_all();
					if (g_mt) nudge_all();
				} else {
					if (g_mt && !w->sleeping) { // spin a little before sleeping: a wake from another worker usually comes within microseconds (a sleep costs two system calls and a thread wake-up)
						const uint32_t h0 = w->hint.load(std::memory_order_relaxed);
						const int64_t until = w->young_wait ? real_now() + w->young_wait : 0; // a young task elsewhere: wait for it to become stealable instead of sleeping
						unlock_mu();
						bool got = false;
						if (until) { for (int i = 0; !(got = w->hint.load(std::memory_order_relaxed) != h0) && ((i & 63) || real_now() < until); i++) cpu_relax(); }
						else for (int i = 0; i < 3000 && !(got = w->hint.load(std::memory_order_relaxed) != h0); i++) cpu_relax();
						if (until && !got) { lock_mu(); continue; }
						lock_mu();
						if (got || w->hint.load(std::memory_order_relaxed) != h0) continue; // work arrived (the lock stays held: the loop top does not take it twice); a push between the last look and the lock is caught here
					}
					idle_wait();
				}
				unlock_mu();
				continue;
			}
		} else if ((++w->iter & 31) == 0 && (!tm_empty() || w->io_waiters)) {
			poll_now();
		}
		if (G.lazy && (G.flip_now || lazy_due())) { G.flip_now = false; start_pool_threads(); } // two long tasks: the second one is still unstarted here (picking first would run it on this worker)
		if (!t) t = pick();
		t->state = RUNNING;
		t->yielded = t->asked = false;
		if (G.lazy) { // the first sixteen tasks and then one in eight are timed: the pool starts only when tasks that ended were long (flip_wanted)
			if (!t->started && t != G.root) {
				if (++w->sample <= 16 || (w->sample & 7) == 0) t->t_start = real_now();
				if (!G.first_start) G.first_start = coarse_now();
			}
		} else if (g_mt && !t->started && (++w->sample & 7) == 0) t->t_start = real_now(); // one task in eight is timed
		if (!t->started && t->site) t->site->began.fetch_add(1, std::memory_order_relaxed);
		t->started = true;
		w->cur = t;
		w->busy = true;
		if (g_mt) kick_idle();
		else if (G.lazy && G.flip_wanted && lazy_wants_pool()) start_pool_threads(); // the tasks that ended outlast a hand-off and an unstarted one is a steal age old: the pool starts now, between two tasks
		w->st.switches++;
		unlock_mu();
#ifdef YS_CTX_FIBER
		if (!t->limit) SwitchToFiber(t->ctx.fib); // a fresh fiber only learns its stack bounds by running: fiber_entry measures them and switches straight back
#endif
		g_stack_limit = t->limit;
		g_budget = (G.lazy && G.budget > 100000 ? 100000 : G.budget);
		if (g_hooks) g_hooks->enter(t->user);
		SpawnSite *const site = (g_mt || G.lazy) && t->site && !G.det && !w->solo && t->site->seen.load(std::memory_order_relaxed) < kSiteSlices ? t->site : nullptr;
		const int64_t in = site ? real_now() : 0;
		g_msgs = 0;
		do_switch(w->ctx, t->ctx);
		if (site && (t->msg_n += g_msgs) > 0) {
			t->msg_run += real_now() - in;
			if (!t->yielded || t->msg_run / t->msg_n >= steal_min_ns()) { // it waits, or a turn ended in the middle of a long message
				measure_site(site, t->msg_run, t->msg_n);
				t->msg_run = t->msg_n = 0;
				if (site_long(site)) spread = site;
			}
		}
		g_vdepth = 0;
		w->cur = nullptr;
		g_stack_limit = nullptr;
		if (g_hooks) {
			g_hooks->leave(t->user);
			if (t->state == DONE) g_hooks->destroy(t->user);
		}
		last = t;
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
void ObjLock::lock_slow() {
	for (int spins = 0;; spins++) {
		uint8_t e = 0;
		if (f.load(std::memory_order_relaxed) == 0 && f.compare_exchange_weak(e, 1, std::memory_order_acquire, std::memory_order_relaxed)) return;
		if (spins < 256) cpu_relax();
		else std::this_thread::yield(); // the holder may be descheduled
	}
}
bool sched_lock_slow() {
	if (t_held) return false;
	g_mu.lock();
	t_held = true;
	return true;
}
void sched_unlock_slow() { unlock_mu(); }
bool sched_release_if_held() { bool h = t_held; unlock_mu(); return h; }

// ---- public API ---------------------------------------------------------------------------------------------
void set_task_stack(size_t bytes) {
	if (PC.started) throw std::logic_error("ys::set_task_stack after the first task");
	PC.stack = std::max<size_t>(16384, (bytes + 4095) & ~size_t(4095));
}
void set_guard_slots(size_t n) { PC.guard_slots = n; }
void set_workers(int n) { G.nworkers_cfg = n; }
int workers() { return G.nworkers; }
int current_worker() { return W->id; }
void set_deterministic(uint64_t seed) {
	G.det = true;
	W->rng = seed;
	W->vclock = 0;
}
void set_context_hooks(const ContextHooks *h) { g_hooks = h; }
void set_budget(int n) { G.budget = std::max(1, n); }
void set_stack_overflow_hook(StackOverflowHook h) { g_hook = h; }
void stack_overflow_now() { overflow(PC.stack); }

bool in_task() { return W->cur != nullptr; }
bool task_deadline_hit(Task *t) { return t && t->deadline_hit; }
int task_prio(Task *t) { return t->prio; }
int task_base_prio(Task *t) { return t->base; }
void set_task_prio(Task *t, int p) { // inheritance: the level a task runs at now (a queued one moves to the new level's queue of its home worker)
	Lk lk;
	if (t->prio == p) return;
	if (t->state == READY) {
		std::deque<Task *> &q = t->prio == 1 ? t->home->runq : t->prio == 2 ? t->home->rq_hi : t->home->rq_lo;
		auto it = std::find(q.begin(), q.end(), t);
		const bool queued = it != q.end();
		if (queued) q.erase(it);
		t->prio = (int8_t)p;
		if (queued) make_ready(t); // (a task in its worker's private list is queued by its new level when the list is drained)
		return;
	}
	t->prio = (int8_t)p;
}
bool cancelled() { return W->cur && W->cur->cancelled.load(std::memory_order_relaxed); }
void check_cancel() {
	if (W->cur && cut(W->cur)) throw Cancelled();
}
ShieldState set_shield(const ShieldState &s) {
	Task *t = W->cur;
	if (!t) return {};
	ShieldState old{t->shield.load(std::memory_order_relaxed), t->grace_ns.load(std::memory_order_relaxed)};
	t->grace_ns.store(s.grace_ns, std::memory_order_relaxed);
	t->shield.store(s.on, std::memory_order_seq_cst); // first the shield, then the look at `cancelled`; cancel_task() does it the other way round: one of the two sees the other
	if (!t->cancelled.load(std::memory_order_seq_cst)) return old;
	Lk lk;
	old.end_ns = t->grace_end;
	t->grace_end = s.end_ns;
	t->grace_over = false;
	if (s.on && s.grace_ns >= 0) grace_begin(t);
	else if (t->has_dl) { t->home->dls.erase(t->dkey); t->has_dl = false; }
	return old;
}
bool cancel_pending() { return W->cur && W->cur->cancelled.load(std::memory_order_relaxed); }
bool cancel_due() { return W->cur && cut(W->cur); }
void pass_cancel(const Handle *h) {
	Lk lk;
	if (W->cur) W->cur->awaits = h ? h->js_ : nullptr;
}
Task *current_task_ptr() { return W->cur; }
void wake_task(Task *t) {
	Lk lk;
	wake(t);
}
void set_quiesce_hook(bool (*h)()) { g_quiesce = h; }
int64_t now_ns() { return G.det ? W->vclock : real_now(); }

void sync_point() {
	if (G.det && W->cur && (next_rand() & 3) == 0) yield(); // design 12.1: default switch chance 1/4
}

static void yield_turn(bool asked) { // asked: the program's own yield(), which lets every ready task go first; else a preemption turn
	Task *t = need_task("yield");
	check_cancel();
	Lk lk;
	if (runq_empty()) poll_now();
	if (runq_empty()) return;
	t->yielded = true;
	t->asked = asked;
	make_ready(t);
	park();
}
void yield() { yield_turn(true); }

void block_on(WaitList &wl) {
	Task *t = need_task("block_on");
	Lk lk;
	check_cancel(); // under the lock: a cancel that comes later finds the task parked and wakes it
	wl_push(wl, t);
	t->state = BLOCKED;
	park();
}
bool wake_one(WaitList &wl) {
	if (wl.olk) { // an ObjLock list: the caller holds the lock (several workers), the scheduler lock is taken only when the waiter is not a plain wait on this worker
		for (;;) {
			Task *t = wl.head;
			if (!t) return false;
			wl_unlink_o(t, wl);
			State was;
			if (!claim(t, was)) continue; // it was woken by a timer, a cancel or the deadlock search already and takes itself off the list: the next waiter is ours
			if (!g_mt || (was == BLOCKED && t->home == W)) finish_wake(t, was);
			else { Lk lk; finish_wake(t, was); }
			return true;
		}
	}
	Lk lk;
	for (;;) {
		Task *t = wl.head;
		if (!t) return false;
		wl_unlink(t);
		State was;
		if (!claim(t, was)) continue;
		finish_wake(t, was);
		return true;
	}
}
void wake_all(WaitList &wl) {
	while (wake_one(wl)) {
	}
}

void sleep_ns(int64_t ns) {
	Task *t = need_task("sleep_ns");
	sync_point();
	if (ns <= 0) return yield();
	Lk lk;
	check_cancel();
	t->tkey = {now_ns() + ns, W->timer_seq++};
	W->timers[t->tkey] = t;
	t->state = SLEEPING;
	park();
}

bool block_on_until(WaitList &wl, int64_t deadline_ns) {
	Task *t = need_task("block_on_until");
	Lk lk;
	check_cancel();
	t->timed_out = false;
	wl_push(wl, t);
	t->tkey = {deadline_ns, W->timer_seq++};
	W->timers[t->tkey] = t;
	t->state = SLEEPING;
	park();
	return t->timed_out;
}

// Park on a list of an object with its own lock. The ObjLocks are held; the task registers, declares itself blocked (seq_cst) and looks at its cancel flag once more: a cancel that
// saw the task still running only set the flag, and without this look the task would sleep through it.
static bool block_ols_core(WaitList &wl, const ObjLocks &ls, bool timed, int64_t deadline_ns) {
	Task *t = need_task("block_on_ols");
	check_cancel();
	t->timed_out = false;
	const State st = timed ? SLEEPING : BLOCKED;
	// a list of an ObjLock needs only that lock to be joined; a scheduler-lock list (a select's) and the timers need the scheduler lock (taken after the ObjLocks: the lock order)
	if (timed || !wl.olk) {
		Lk lk;
		wl_push(wl, t);
		if (timed) {
			t->tkey = {deadline_ns, W->timer_seq++};
			W->timers[t->tkey] = t;
		}
		t->state.seq(st);
	} else {
		wl_push(wl, t);
		t->state.seq(st);
	}
	if (t->cancelled.load(std::memory_order_seq_cst) && (!t->shield || t->grace_over)) {
		State e = st;
		if (t->state.cas(e, RUNNING)) { // nobody claimed it: leave without parking
			Lk lk;
			if (timed) W->timers.erase(t->tkey);
			if (wl.olk) wl_unlink_o(t, wl);
			else wl_unlink(t);
			throw Cancelled();
		}
	}
	park(&ls);
	return t->timed_out;
}
void block_on_ols(WaitList &wl, const ObjLocks &ls) { block_ols_core(wl, ls, false, 0); }
bool block_on_until_ols(WaitList &wl, const ObjLocks &ls, int64_t deadline_ns) { return block_ols_core(wl, ls, true, deadline_ns); }

uint32_t wait_fd(int fd, uint32_t events) { return wait_fd_for(fd, events, -1); }
// timeout_ns < 0: no limit. Returns the ready events, 0 when the time ran out.
uint32_t wait_fd_for(int fd, uint32_t events, int64_t timeout_ns) {
	Task *t = need_task("wait_fd");
	Lk lk;
	check_cancel();
	t->timed_out = false;
#ifdef YS_IO_POLL
	t->io_events = events;
	W->iow.push_back(t);
#else
	ensure_epoll();
	epoll_event ev{};
	ev.events = events | EPOLLONESHOT;
	ev.data.u64 = W->io_tickets;
	t->io_src = fd;
	// epoll holds one entry per descriptor: a second task that waits for the same one (a reader and a writer of a socket, two tasks that accept) watches a duplicate
	if (!W->io_fds.insert(fd).second) {
		fd = fcntl(fd, F_DUPFD_CLOEXEC, 0);
		t->io_dup = true;
	}
	if (fd < 0 || (epoll_ctl(W->epfd, EPOLL_CTL_ADD, fd, &ev) != 0 && (errno != EEXIST || epoll_ctl(W->epfd, EPOLL_CTL_MOD, fd, &ev) != 0))) {
		const int e = errno;
		if (!t->io_dup) W->io_fds.erase(fd);
		else if (fd >= 0) close(fd);
		t->io_dup = false;
		throw std::runtime_error(std::string("ys::wait_fd: epoll_ctl: ") + strerror(e));
	}
#endif
	t->io_fd = fd;
#ifndef YS_IO_POLL
	W->io_wait[t->io_ticket = W->io_tickets++] = t;
#endif
	if (timeout_ns >= 0) {
		t->tkey = {now_ns() + timeout_ns, W->timer_seq++};
		W->timers[t->tkey] = t;
		t->io_timed = true;
	}
	t->state = IOWAIT;
	W->io_waiters++;
	park();
	t->io_timed = false;
	return t->timed_out ? 0 : t->io_events;
}

void tick_slow() {
	g_budget = (G.lazy && G.budget > 100000 ? 100000 : G.budget);
	Task *t = W->cur;
	if (!t) return;
	if (cut(t)) throw Cancelled();
	{
		Lk lk;
		look_held();
		if (g_mt) kick_idle();
		else if (G.lazy && !G.flip_now && lazy_wants_pool()) G.flip_now = G.flip_wanted = true; // the loop starts the pool at the yield below
		if (runq_empty() && tm_empty() && W->io_waiters == 0) return; // alone on this worker: nothing else could run here
	}
	yield_turn(false);
}

void chunk_poll() {
	static YS_TLS int64_t last = 0;
	const int64_t n = coarse_now();
	if (n - last < 1000000) return;
	last = n;
	tick_slow();
}

void call_done() {
	static YS_TLS int64_t last = 0;
	const int64_t n = coarse_now();
	if (n - last < 1000000) return;
	last = n;
	if (g_budget > 0 && !G.det && W->cur) g_budget = 0;
}

static JoinState *spawn_to(Sched *home, std::function<void()> fn, int prio, bool pinned, SpawnSite *site = nullptr);
Handle spawn(std::function<void()> fn, int prio) {
	sync_point();
	// the child starts on its parent's worker (spawn + join stays local); an idle worker steals what waits unstarted for a while (steal()); a task of a Thread.start thread is stolen like any other (unless set_pin_children: a program that calls C)
	SpawnSite *const site = g_site;
	g_site = nullptr;
	if (site && !G.det && !W->solo && site_long(site)) want_pool(); // known from the tasks it made before
	if (W->spread) {
		W->spread = false;
		if (g_mt && !G.det && !W->solo) { // want_pool: the task goes to the worker with the fewest live tasks at once and stays there (left here, all of a server's connections would start on the worker that accepts)
			Lk lk;
			Sched *h = W;
			for (int i = 0; i < G.nworkers; i++) if (G.workers[(size_t)i]->live < h->live) h = G.workers[(size_t)i];
			Handle r(spawn_to(h, std::move(fn), prio, true, site));
			if (h != W) nudge(h);
			return r;
		}
	}
	return Handle(spawn_to(W, std::move(fn), prio, W->solo && G.pin_children, site));
}
static JoinState *spawn_to(Sched *home, std::function<void()> fn, int prio, bool pinned, SpawnSite *site) {
	Lk lk; // placement, the pool's chunk table, the live lists and the run queues
#ifdef YS_CTX_FIBER
	pool_init();
	const bool custom = g_root_stack != 0;
	char *slot = nullptr;
	Task *t = new (::operator new(sizeof(Task), std::align_val_t(64))) Task();
	const size_t reserve = custom ? g_root_stack : PC.stack + kHeadroom + 4 * kGuard + 16384; // PC.stack usable + the unwinder's headroom + the guard page and its guarantee
	g_root_stack = 0;
	t->ctx.fib = CreateFiberEx(0, reserve, FIBER_FLAG_FLOAT_SWITCH, fiber_entry, t);
	if (!t->ctx.fib) { fprintf(stderr, "ys: CreateFiberEx failed (error %lu)\n", GetLastError()); abort(); }
#else
	bool custom = g_next_slot != nullptr;
	char *slot = custom ? g_next_slot : pool_alloc();
	uintptr_t top = reinterpret_cast<uintptr_t>(slot) + (custom ? g_next_bytes : PC.slot_bytes);
	g_next_slot = nullptr;
	uintptr_t a = (top - sizeof(Task)) & ~uintptr_t(63);
	Task *t = new (reinterpret_cast<void *>(a)) Task();
#endif
	t->fn = std::move(fn);
	t->base = t->prio = (int8_t)(prio >= 0 ? prio : W->cur ? W->cur->base : 1); // a child starts at its parent's own level, not a boosted one
	if (t->base != 1) g_prio_used.store(true, std::memory_order_relaxed);
	t->home = home;
	t->pinned = pinned;
	t->site = site;
	if (site && site_long(site)) t->hot = G.hot = true;
	t->pooled = !custom;
	t->slot = slot;
#ifndef YS_CTX_FIBER
	t->limit = slot + kGuard + kHeadroom;
#endif
	JoinState *js = new JoinState();
	js->task = t;
	t->js = js;
#ifndef YS_CTX_FIBER
	t->ctx.lo = slot + kGuard;
	t->ctx.size = a - reinterpret_cast<uintptr_t>(t->ctx.lo);
#endif
#if defined(YS_CTX_FIBER)
	// the fiber was created above and starts in fiber_entry
#elif defined(YS_CTX_UCONTEXT)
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
	t->anext = home->live_head;
	if (home->live_head) home->live_head->aprev = t;
	home->live_head = t;
	home->live++;
	live_add(1);
	W->st.spawned++;
	if (G.pool_pending && !G.lazy && !G.wd_armed) arm_watchdog();
	t->state = READY;
	queue_push(home, t); // not make_ready: a new task goes to the shared queue at once (the lock is held), where an idle worker can see it
	if (g_mt || G.lazy) t->born = coarse_now();
	return js;
}

void run(std::function<void()> root, char *slot, size_t bytes) {
#ifdef YS_CTX_FIBER
	(void)slot;
	g_root_stack = bytes; // no region to hand over: the root's fiber just reserves this much
	pool_init();
#else
	if (slot) {
		pool_init();
		mprotect(slot, kGuard, PROT_NONE);
		g_next_slot = slot;
		g_next_bytes = bytes;
	}
#endif
	run(std::move(root));
}
namespace {
void (*g_thread_init)() = nullptr;
void worker_thread(Sched *w) {
	W = w;
	thread_altstack(w);
	if (g_thread_init) g_thread_init();
	loop();
#ifdef YS_CTX_FIBER
	ConvertFiberToThread();
#endif
}
void start_pool_threads() { // the scheduler lock is held; workers [1, nworkers) are the pool
	G.pool_pending = false;
	if (G.lazy) { // worker 0, between two tasks: no task is running, so nothing can be inside a scope that took no lock except the parked ones (park() fixes those when they resume)
		G.lazy = G.flip_wanted = G.flip_now = false;
		g_mt = true;
		lock_mu();
		const int64_t b = coarse_now() - steal_age_ns(); // the tasks that wait unstarted are old enough to be taken at once: the tasks that ended showed that they are worth it
		for (Task *t = W->live_head; t; t = t->anext) if (!t->started) t->born = b;
	}
	for (int i = 1; i < G.nworkers; i++) G.pool_thr.emplace_back(worker_thread, G.workers[(size_t)i]);
}
void watchdog_main() {
	{
		std::unique_lock<std::mutex> lk(G.wd_mu);
		G.wd_cv.wait_for(lk, std::chrono::nanoseconds(steal_age_ns() + 2000000), [] { return G.wd_stop; });
		if (G.wd_stop) return;
	}
	lock_mu(); // this thread is no worker: the lock is all it takes
	if (G.pool_pending && G.running && G.live.load(std::memory_order_relaxed) > 0) start_pool_threads();
	unlock_mu();
}
void arm_watchdog() { // the scheduler lock is held
	G.wd_armed = true;
	G.wd = std::thread(watchdog_main);
}
} // namespace
void set_thread_init_hook(void (*h)()) { g_thread_init = h; }
void set_threads(bool on) { G.threads_cfg = on; }
void set_pin_children(bool on) { G.pin_children = on; }
void want_pool() { if (G.lazy) G.flip_now = true; W->spread = true; }

// ---- Thread.start: an OS thread of its own ---------------------------------------------------------------------------------
// One Sched per thread, not in the pool: its thread runs the thread's task and the tasks that one spawns (all pinned to it) and exits when they are done. A long C call or an OS sleep in the
// thread's task blocks that thread only. The thread's task joins, sends and locks like every task: a wake from another worker goes through the home queue and a nudge.
static std::vector<std::unique_ptr<Sched>> &solo_store() {
	static std::vector<std::unique_ptr<Sched>> v;
	return v;
}
static void solo_thread(Sched *w) {
	W = w;
	thread_altstack(w);
	if (g_thread_init) g_thread_init();
	loop();
	lock_mu();
	G.workers.erase(std::find(G.workers.begin(), G.workers.end(), w));
	G.solo_free.push_back(w);
	G.solos.fetch_sub(1, std::memory_order_release);
	unlock_mu();
}
Handle spawn_thread(std::function<void()> fn, int prio) {
	if (!G.threads_cfg || G.det || !g_mt || !G.running) return spawn(std::move(fn), prio);
	sync_point();
	Lk lk;
	Sched *S;
	if (!G.solo_free.empty()) {
		S = G.solo_free.back();
		G.solo_free.pop_back();
		if (S->thr.joinable()) S->thr.join(); // it has put itself on the list: only its return is left
	} else {
		solo_store().push_back(std::make_unique<Sched>());
		S = solo_store().back().get();
	}
	S->solo = true;
	S->id = (int)G.workers.size() + 1000;
	S->busy = S->sleeping = false;
	G.workers.push_back(S);
	G.solos.fetch_add(1, std::memory_order_relaxed);
	g_site = nullptr;
	Handle h(spawn_to(S, std::move(fn), prio, true));
	S->thr = std::thread(solo_thread, S);
	return h;
}

void run(std::function<void()> root) {
	if (G.running) throw std::logic_error("ys::run is not reentrant");
	G.running = true;
	G.root_done = G.draining = G.deadlock = G.gave_up = false;
	W = &g_main0;
	G.workers.assign(1, &g_main0);
	g_main0.id = 0;
	std::exception_ptr exc;
	{
		pool_init();
		Handle h = spawn([&] {
			try {
				root();
			} catch (...) {
				exc = std::current_exception();
			}
		});
		G.root = W->live_head; // newest task
		int n = G.det ? 1 : G.nworkers_cfg > 0 ? G.nworkers_cfg : (int)std::max(1u, std::thread::hardware_concurrency());
		if (n > 256) n = 256;
		G.nworkers = n;
		static std::vector<std::unique_ptr<Sched>> extra; // the other workers' schedulers are kept between runs (their stack pools are reused)
		while ((int)extra.size() < n - 1) { extra.push_back(std::make_unique<Sched>()); extra.back()->id = (int)extra.size(); }
		for (int i = 0; i < n - 1; i++) G.workers.push_back(extra[(size_t)i].get());
		const bool eager = G.threads_cfg && !G.det;
		if (eager) g_mt = true; // Thread.start threads need the locks even when the pool is one worker
		G.pool_pending = n > 1; // the threads start when a task could be old enough to be stolen (watchdog_main, kick_idle)
		G.flip_wanted = G.flip_now = false;
		G.first_start = 0;
			G.lazy = n > 1 && !eager; // no Thread.start: not even the locks until then
		G.wd_armed = G.wd_stop = false;
		loop();
		{
			std::lock_guard<std::mutex> lk(G.wd_mu);
			G.wd_stop = true;
		}
		G.wd_cv.notify_all();
		if (G.wd.joinable()) G.wd.join();
		for (auto &th : G.pool_thr) th.join(); // (started by the watchdog or kick_idle; nothing starts them any more)
		G.pool_thr.clear();
		G.pool_pending = G.lazy = false;
		while (G.solos.load(std::memory_order_acquire) > 0) std::this_thread::yield(); // a thread that is still in its body (a long C call): every task is done, so it ends soon
		for (auto &s : solo_store()) if (s->thr.joinable()) s->thr.join();
		g_mt = false;
	}
	G.root = nullptr;
	G.running = false;
	bool dead = G.deadlock;
	size_t left = G.live.load();
	if (left) { // loop gave up with tasks alive: their stacks are lost, do not run again
		fprintf(stderr, "ys: %zu tasks could not be unwound\n", left);
		abort();
	}
	if (dead) throw DeadlockError("deadlock: every task is blocked and no timer or IO wait is pending");
	if (exc) std::rethrow_exception(exc);
}

Stats stats() {
	Stats s{};
	size_t n = std::max<size_t>(1, G.workers.size());
	for (size_t i = 0; i < n; i++) {
		Sched *w = G.workers.empty() ? &g_main0 : G.workers[i];
		s.spawned += w->st.spawned;
		s.switches += w->st.switches;
		s.stacks_mapped += w->st.stacks_mapped;
		s.stacks_free += w->pool.freel.size();
		s.live += w->live;
	}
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
	Lk lk;
	if (js_->done.load(std::memory_order_acquire)) report_unjoined(js_);
	js_release(js_);
}
void Handle::cancel_after(int64_t ns) {
	Lk lk;
	if (!js_ || !js_->task) return;
	Task *t = js_->task;
	Sched *h = t->home;
	if (t->has_dl) { h->dls.erase(t->dkey); t->has_dl = false; }
	if (ns <= 0) return;
	t->dkey = {now_ns() + ns, h->timer_seq++};
	h->dls[t->dkey] = t;
	t->has_dl = true;
	if (h != W) nudge(h); // its timer wait must be recomputed
}
bool Handle::deadline_hit() const { Lk lk; return js_ && (js_->task ? js_->task->deadline_hit : js_->deadline_hit); }
Task *Handle::task_ptr() const { Lk lk; return js_ ? js_->task : nullptr; }
bool Handle::done() const { return js_ && js_->done.load(std::memory_order_acquire); }
WaitList &Handle::waiters() { return js_->waiters; }
void Handle::join() {
	if (!js_) throw std::logic_error("ys::Handle::join on an empty handle");
	need_task("join");
	check_cancel();
	Lk lk;
	while (!js_->done.load(std::memory_order_acquire)) block_on(js_->waiters);
	result();
}
void Handle::result() {
	Lk lk;
	js_->observed = true;
	if (js_->exc) std::rethrow_exception(js_->exc);
}
void Handle::cancel() {
	Lk lk;
	if (js_ && js_->task) {
		Task *t = js_->task;
		cancel_task(t);
		if (t->home != W) nudge(t->home);
	}
}

// ---- task-local storage -----------------------------------------------------------------------------------
int tls_register(TlsDtor d) {
	tls_dtors().push_back(d);
	return int(tls_dtors().size() - 1);
}
void *&tls_slot(int key) {
	std::vector<void *> &v = W->cur ? W->cur->tls : main_tls().v;
	if (size_t(key) >= v.size()) v.resize(size_t(key) + 1, nullptr);
	return v[size_t(key)];
}

} // namespace ys
#endif
