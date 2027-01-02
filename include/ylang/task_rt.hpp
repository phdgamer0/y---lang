// Native task runtime (concurrency proposal, "Native task runtime"): stackful tasks, a scheduler of one or more workers
// (docs/concurrency-workers.md: a task is pinned to the worker that starts it), timers/IO waits (epoll + timerfd), channels, cancellation, deadlock detection.
// Linux x86-64 and arm64, macOS (ucontext + poll). Link src/task_rt.cpp and the context switch of the platform (CMake target ylang_task_rt).
//
// Layout rule for the later multi-worker version: a Task is self contained (its own stack slot, wait link,
// task-local storage, join state). Only Sched (run queue, timers, epoll) knows about workers.
#pragma once
#include "task_platform.hpp"
#ifndef YS_NATIVE_TASKS
#error "native tasks not available on this platform yet (Linux x86-64 and arm64 and macOS; Windows follows)"
#endif
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <stdexcept>
#include <string>
#include <utility>
#ifdef _MSC_VER
#include "msvc_compat.hpp" // like the other public headers (this header is Linux-only today)
#endif

#if defined(__GNUC__) || defined(__clang__)
#ifndef YS_TLS
#define YS_TLS thread_local __attribute__((tls_model("initial-exec")))
#endif
#else
#ifndef YS_TLS
#define YS_TLS thread_local
#endif
#endif

namespace ys {

// Thrown at a switch point (yield, block, sleep, send/recv, join, tick) of a cancelled task.
struct Cancelled : std::exception {
	const char *what() const noexcept override { return "task cancelled"; }
};
struct ClosedError : std::runtime_error {
	using std::runtime_error::runtime_error;
};
// Thrown by run() when no task can ever run again (no runnable task, no timer, no IO wait). The blocked tasks
// were cancelled and unwound first.
struct DeadlockError : std::runtime_error {
	using std::runtime_error::runtime_error;
};

struct Task;
struct JoinState;

struct ObjLock;
// Intrusive FIFO of blocked tasks (a task waits on at most one list). A list is guarded either by the scheduler lock (`olk` null) or, for the hot lists of a Channel, by the
// object's own ObjLock, which the caller of block_on_ols / wake_one / wake_all holds (several workers; with one worker nothing is locked).
struct WaitList {
	Task *head = nullptr, *tail = nullptr;
	ObjLock *olk = nullptr;
	bool empty() const { return !head; }
};

// ---- configuration: call before the first spawn/run -------------------------------------------------
void set_task_stack(size_t bytes);              // usable stack per task, rounded up to 4 KB, min 16 KB; default 64 KB (128 KB on macOS arm64)
void set_guard_slots(size_t n);                 // stacks with a guard page (VMAs are limited); default 20000
void set_deterministic(uint64_t seed);          // seeded run-queue choice + virtual clock (--deterministic=SEED)
void set_budget(int back_edges);
void set_workers(int n);                        // worker threads for run(): 1 (the default), n, or 0 = hardware threads; run() uses 1 under --deterministic
int workers();                                  // the number of workers of the running (or last) run()
int current_worker();                           // index of the worker thread running the caller (0 = the thread that called run(); also 0 outside run)                // task_tick() budget between preemption checks; default 10000
using StackOverflowHook = void (*)(size_t stack_bytes); // runs in a signal handler: async-signal-safe calls only
void set_stack_overflow_hook(StackOverflowHook h);      // default: RecursionError text on stderr, _exit(1)

// Per-task state of a host runtime's globals (strict_rt's call depth, stack floor, ...): `enter` runs on the scheduler just before a
// task is switched in, `leave` right after it switched out, `destroy` when the task is done. `st` is the task's own slot (null at first).
struct ContextHooks {
	void (*enter)(void *&st);
	void (*leave)(void *&st);
	void (*destroy)(void *&st);
};
void set_context_hooks(const ContextHooks *h);
void set_thread_init_hook(void (*h)()); // runs once on every worker thread (not the first) before it schedules: initialises the host runtime's thread-local state

// The scheduler lock: with several workers one process-wide mutex protects the shared scheduler and synchronisation state (wait lists, join states, task states, the
// run queues). User code never runs under it. Reentrant per thread; a task that parks drops it and takes it again when it resumes. With one worker it is a no-op
// (`g_mt` is false: one load and a branch).
extern bool g_mt;
// One worker that may turn into a pool later (Concurrency 1.4.1): while `g_mt` is still false a scope counts itself in `g_vdepth` (the scopes the parked task is inside); when the pool starts,
// a task that parks inside such a scope takes the lock when it resumes, and the scope that ends last lets it go (the destructors). Per thread; a parked task keeps its own count.
inline YS_TLS int g_vdepth = 0;
bool sched_lock_slow();
void sched_unlock_slow();
struct SchedLock {
	bool took = false, virt = false;
	explicit SchedLock(bool take = true) {
		if (take) {
			if (__builtin_expect(g_mt, 0)) took = sched_lock_slow();
			else { g_vdepth++; virt = true; }
		}
	}
	~SchedLock() {
		if (took) sched_unlock_slow();
		else if (virt && --g_vdepth == 0 && __builtin_expect(g_mt, 0)) sched_unlock_slow(); // the pool started while this task was parked in the scope (park() took the lock for it)
	}
	SchedLock(const SchedLock &) = delete;
	SchedLock &operator=(const SchedLock &) = delete;
};

// The lock of one runtime object (a Channel): a spin lock that is taken only while several workers run (like SchedLock). Lock order: ObjLock, then the scheduler lock; a task that
// parks gives back every ObjLock it holds (block_on_ols) and takes them again, then the scheduler lock, when it resumes. Several ObjLocks are taken in address order.
struct ObjLock {
	std::atomic<uint8_t> f{0};
	void lock() { if (__builtin_expect(g_mt, 0)) lock_slow(); }
	void unlock() { if (__builtin_expect(g_mt, 0)) f.store(0, std::memory_order_release); }
	ObjLock() = default;
	ObjLock(const ObjLock &) = delete;
	ObjLock &operator=(const ObjLock &) = delete;
private:
	void lock_slow();
};
struct ObjLocks { // the locks a parking task gives back (sorted by address, no duplicates)
	ObjLock *const *v;
	size_t n;
};
struct ObjGuard {
	ObjLock &l;
	explicit ObjGuard(ObjLock &x) : l(x) { l.lock(); }
	~ObjGuard() { l.unlock(); }
	ObjGuard(const ObjGuard &) = delete;
	ObjGuard &operator=(const ObjGuard &) = delete;
};

inline void cpu_relax() {
#if defined(__x86_64__) || defined(__i386__)
	__builtin_ia32_pause();
#elif defined(__aarch64__)
	__asm__ __volatile__("yield");
#endif
}
bool sched_release_if_held();
// Several workers only: drop the scheduler lock (if this thread holds it) and spin up to `iters` turns until `pred()` is true, then take the lock again. A short wait for something
// another worker is about to do (a mutex that is held for a few instructions) costs far less than parking the task and waking it through another thread. Returns pred()'s last value.
template <class P> inline bool spin_wait(int iters, P pred) {
	if (!g_mt) return false;
	const bool had = sched_release_if_held();
	bool ok = false;
	for (int i = 0; i < iters && !(ok = pred()); i++) cpu_relax();
	if (had) sched_lock_slow();
	return ok;
}

// ---- tasks ---------------------------------------------------------------------------------------------
class Handle {
public:
	Handle() = default;
	Handle(const Handle &) = delete;
	Handle &operator=(const Handle &) = delete;
	Handle(Handle &&o) noexcept : js_(o.js_) { o.js_ = nullptr; }
	Handle &operator=(Handle &&o) noexcept;
	~Handle();
	bool valid() const { return js_ != nullptr; }
	bool done() const;
	WaitList &waiters(); // joiners park here until done()
	void join();   // blocks the calling task; rethrows the task's exception (Cancelled included)
	void result(); // of a task that is done: rethrows what ended it (no look at a cancellation of the caller)
	void cancel(); // sets the flag and wakes the task from whatever it waits on
	void cancel_after(int64_t ns); // a deadline: the task is cancelled when it passes (0 clears it); deadline_hit() tells it from a plain cancel
	bool deadline_hit() const;
	Task *task_ptr() const; // the running task, null once it is done
private:
	friend Handle spawn(std::function<void()>, int);
	friend Handle spawn_thread(std::function<void()>, int);
	friend void pass_cancel(const Handle *);
	explicit Handle(JoinState *j) : js_(j) {}
	JoinState *js_ = nullptr;
};

// Start a task. Allowed before run() (it starts when run() does) and from inside any task.
Handle spawn(std::function<void()> fn, int prio = -1); // prio: 0 low, 1 normal, 2 high; -1 = the spawning task's own level
// `Thread.start`: the task gets an OS thread of its own (see set_threads); a task it spawns stays on that thread. Without set_threads(true), under --deterministic and outside run() it is spawn().
Handle spawn_thread(std::function<void()> fn, int prio = -1);
void set_pin_children(bool on);                 // before run(): tasks that a Thread.start thread spawns never leave it (default: pool workers may steal them)
// The tasks one `spawn` of the program makes. A long-lived task that takes messages from a channel never ends, so nothing measures it: what it costs per message is measured instead, and when that is
// more than a hand-off to another worker, the tasks of its spawn are spread over the workers at once. Tiny messages stay on one worker.
struct SpawnSite {
	std::atomic<int64_t> msg_ns{0}; // moving average of the running time per received message (0: not known)
	std::atomic<int> seen{0};       // slices measured
	std::atomic<int> began{0};      // tasks of it that have started
	const bool crew;                // they loop over a channel and print nothing: while one of them waits for its first message, its brothers are not started (they would only wait as well, bound to this worker)
	explicit constexpr SpawnSite(bool c) : crew(c) {}
};
inline YS_TLS SpawnSite *g_site = nullptr; // set before spawn: the site of the next task
inline YS_TLS int g_msgs = 0;              // messages received since the running task was switched in
void want_pool(); // call before spawn: that task is worth another worker (a server's connection: it never ends, so nothing measures it): the pool starts before the next task is picked, and the task goes to the worker with the fewest tasks
void set_threads(bool on);                      // before run(): the program may call spawn_thread (the scheduler lock is then on even with one worker)
// Run `root` as the first task and drive the scheduler until it ends; tasks still alive are then cancelled and
// drained. Rethrows the root's exception; throws DeadlockError on quiescence.
void run(std::function<void()> root);
// The same on a stack region the caller mapped (the main program's big stack): its lowest page becomes the guard page.
void run(std::function<void()> root, char *slot, size_t bytes);

bool in_task();
void yield();                                    // let other runnable tasks run
void sleep_ns(int64_t ns);                       // timer; under --deterministic a virtual clock jumps instead
int64_t now_ns();                                // monotonic (virtual under --deterministic)
// Park until `fd` is ready for `events` (EPOLLIN, EPOLLOUT, ...); returns the ready events.
uint32_t wait_fd(int fd, uint32_t events);
uint32_t wait_fd_for(int fd, uint32_t events, int64_t timeout_ns); // timeout_ns < 0: no limit; returns 0 when the time ran out
bool cancelled();                                // flag of the current task
void check_cancel();                             // throws Cancelled when flagged (while shielded only when the grace time is over)
struct ShieldState { bool on = false; int64_t grace_ns = -1, end_ns = 0; }; // grace_ns < 0: for as long as it takes; end_ns: when the grace time is over (0: it has not begun)
ShieldState set_shield(const ShieldState &s);    // the running task cleans up: a cancellation does not cut its waits, only the end of the grace time does (counted from the cancellation or, when that came before, from here); gives the state before
bool cancel_pending();                           // cancelled, shielded or not
bool cancel_due();                               // cancelled, and not (or no longer) shielded: the next wait throws
void pass_cancel(const Handle *h);               // the running task cleans up and waits for `h`: a cancellation that comes now goes on to that task (nullptr: no more)
Task *current_task_ptr();
bool task_deadline_hit(Task *t);
// priorities: the level of a task now (after inheritance) and its own; set_task_prio moves it between the run queues
extern std::atomic<bool> g_prio_used; // a task with a non-normal level was spawned: only then does inheritance do any work
int task_prio(Task *t);
int task_base_prio(Task *t);
void set_task_prio(Task *t, int p);
void wake_task(Task *t);                         // make a parked task runnable (it returns from its wait normally)
void set_quiesce_hook(bool (*h)());              // every task is blocked and nothing is pending: return true after waking one (else DeadlockError)
void sync_point();                               // deterministic mode: seeded chance to switch here
void block_on(WaitList &wl);                     // park on a list (throws Cancelled if woken by cancel)
// Park on a list with a deadline (now_ns() based); returns true when the deadline fired, false when a wake came first.
bool block_on_until(WaitList &wl, int64_t deadline_ns);
// The same for a list guarded by ObjLocks (`wl.olk` is one of them; the caller holds all of them): they are given back while parked and held again on return, also when it throws.
void block_on_ols(WaitList &wl, const ObjLocks &ls);
bool block_on_until_ols(WaitList &wl, const ObjLocks &ls, int64_t deadline_ns);
bool wake_one(WaitList &wl); // a list with an `olk`: the caller holds it
void wake_all(WaitList &wl);

// Preemption hook for loop back-edges and calls. One decrement and a branch; the slow path runs once per budget
// and returns at once when nothing else could run.
inline YS_TLS int g_budget = 10000;
void tick_slow();
void call_done(); // after a call into the VM's library (a file, a module), which can take as long as thousands of back-edges: a millisecond after the last time, the next back-edge offers a turn
void chunk_poll(); // between the elements of a split Task.each / map / fold chunk: a leaf function with a counted loop never ticks, so at most once a millisecond this gives the scheduler its chance (start the pool, let a thief in, cancel)
inline void task_tick() {
	if (__builtin_expect(--g_budget < 0, 0)) tick_slow();
}

// Software stack check for stacks beyond the guarded ones (headroom 4 KB below the slot top limit).
inline YS_TLS char *g_stack_limit = nullptr; // lowest allowed sp of the running task (null outside tasks)
[[noreturn]] void stack_overflow_now();
inline void stack_check() {
	if (__builtin_expect(g_stack_limit != nullptr && static_cast<char *>(__builtin_frame_address(0)) < g_stack_limit, 0)) stack_overflow_now();
}

// Statistics (tests, bench).
struct Stats {
	uint64_t spawned = 0, switches = 0, stacks_mapped = 0, stacks_free = 0, live = 0;
};
Stats stats();

// ---- task-local storage ----------------------------------------------------------------------------------
// For the native runtime's thread_locals (strict_rt): one T per task, created on first use, destroyed when the
// task ends. Outside any task it is one per process.
using TlsDtor = void (*)(void *);
int tls_register(TlsDtor d);
void *&tls_slot(int key);
template <class T> class TaskLocal {
public:
	T &get() {
		void *&s = tls_slot(key_);
		if (!s) s = new T();
		return *static_cast<T *>(s);
	}
	T &operator*() { return get(); }
	T *operator->() { return &get(); }
private:
	int key_ = tls_register([](void *p) { delete static_cast<T *>(p); });
};

// ---- channel ----------------------------------------------------------------------------------------------
// Bounded FIFO, capacity >= 1 (rendezvous is not implemented). send blocks when full, recv when empty; a closed
// channel drains, then recv throws ClosedError; send on a closed channel throws ClosedError.
template <class T> class Channel {
public:
	explicit Channel(size_t capacity = 1) : cap_(capacity ? capacity : 1) {}
	Channel(const Channel &) = delete;
	Channel &operator=(const Channel &) = delete;
	~Channel() {
		if (!sendq_.empty() || !recvq_.empty()) std::terminate(); // a task would wait on a dead list
	}
	void send(T v) {
		SchedLock lk_;
		sync_point();
		check_cancel();
		for (;;) {
			if (closed_) throw ClosedError("send on a closed channel");
			if (q_.size() < cap_) break;
			block_on(sendq_);
		}
		q_.push_back(std::move(v));
		wake_one(recvq_);
	}
	T recv() {
		SchedLock lk_;
		sync_point();
		check_cancel();
		for (;;) {
			if (!q_.empty()) {
				T v = std::move(q_.front());
				q_.pop_front();
				wake_one(sendq_);
				return v;
			}
			if (closed_) throw ClosedError("receive from a closed channel");
			block_on(recvq_);
		}
	}
	bool try_send(T v) {
		SchedLock lk_;
		if (closed_ || q_.size() >= cap_) return false;
		q_.push_back(std::move(v));
		wake_one(recvq_);
		return true;
	}
	bool try_recv(T &out) {
		SchedLock lk_;
		if (q_.empty()) return false;
		out = std::move(q_.front());
		q_.pop_front();
		wake_one(sendq_);
		return true;
	}
	void close() {
		SchedLock lk_;
		closed_ = true;
		wake_all(sendq_);
		wake_all(recvq_);
	}
	size_t size() const { return q_.size(); }
	bool closed() const { return closed_; }
private:
	size_t cap_;
	std::deque<T> q_;
	bool closed_ = false;
	WaitList sendq_, recvq_;
};

} // namespace ys
