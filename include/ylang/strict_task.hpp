// Native tasks for `#mode=strict` programs (docs/concurrency.md, "Native tasks"): Task[R], Channel[T], Mutex[T], Atomic[T], select, sleep, yield
// on top of the stackful single-worker runtime of ylang/task_rt.hpp. Included by generated code only when the program spawns.
// Linux and macOS (task_platform.hpp); the emitter refuses concurrency on every other platform.
#pragma once
#ifdef _MSC_VER
#include "msvc_compat.hpp" // like the other public headers (this header is Linux-only today)
#endif
#include "ylang/strict_rt.hpp"
#include "ylang/task_rt.hpp"
#include <cstdint>
#include <deque>
#include <algorithm>
#include <atomic>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace ys {
namespace tk {

struct Unit {}; // the value of a task that returns None

// ---- non-template core (src/strict_task_rt.cpp) -------------------------------------------------------------------
[[noreturn]] void raise_cancelled();
[[noreturn]] void raise_closed(bool empty, int line, int col);
[[noreturn]] void raise_timeout(const char *what, double seconds, int line, int col);
int64_t deadline_ns(double seconds); // now + seconds; a time that does not fit (1e10 seconds, infinity) is "never"
inline void check_timeout(double seconds, int line, int col) { if (!(seconds >= 0)) ys::raise("ValueError", "timeout must not be negative", line, col); }
long current_id();
void sleep_s(double seconds, int line, int col);
void yield_(int line, int col);
void block(ys::WaitList &wl, const char *what, int line, int col);                      // park (CancelledError, DeadlockError converted)
bool block_until(ys::WaitList &wl, double seconds, const char *what, int line, int col); // true = timed out
// the same for a list guarded by an ObjLock (a Channel's lists; the caller holds the lock(s): they are given back while parked and held again on return, also when it throws)
void block(ys::WaitList &wl, const ys::ObjLocks &ls, const char *what, int line, int col);
bool block_until(ys::WaitList &wl, const ys::ObjLocks &ls, double seconds, const char *what, int line, int col);
void tick_slow();
inline void tick() { if (__builtin_expect(--ys::g_budget < 0, 0)) tick_slow(); }
int run_main(const char *script, void (*body)(), const char *flags);
void sync();                           // deterministic mode: seeded chance to switch
void wait_point();                     // the start of an operation that may wait: a cancelled task does not begin it, also where it would not have to wait (then sync())
uint64_t rnd();                        // the select's random choice (seeded under --deterministic)
bool shield_begin();                   // cleanup starts (a finally block, a handler of a CancelledError): a cancellation does not cut its waits until --cleanup-grace has passed; true: it is part of another cleanup
void shield_end();
bool joiner_cut();                     // the running task is cancelled and does not clean up
void set_id(long id, const std::string &name);
long next_task_id();
std::string &current_name();
void note_wait(const char *what, int line); // what the running task waits in (for the DeadlockError text)

// ---- intrusive reference ---------------------------------------------------------------------------------------------
// The count of a runtime handle (Channel, Mutex, RwLock, Atomic, Task): shared by every worker once there is more than one, so it is atomic then; with one worker
// a plain increment (relaxed load + store). docs/concurrency-workers.md, "Refcounts".
struct RcBase {
	std::atomic<int> rc{0};
	void inc() {
		if (!ys::g_mt) rc.store(rc.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
		else rc.fetch_add(1, std::memory_order_relaxed);
	}
	bool dec() { // true: this was the last reference
		if (!ys::g_mt) { int v = rc.load(std::memory_order_relaxed) - 1; rc.store(v, std::memory_order_relaxed); return v == 0; }
		return rc.fetch_sub(1, std::memory_order_acq_rel) == 1;
	}
	virtual ~RcBase() {}
};
template <class T> struct Ref {
	T *p = nullptr;
	Ref() = default;
	explicit Ref(T *q) : p(q) { if (p) p->inc(); }
	Ref(const Ref &o) : p(o.p) { if (p) p->inc(); }
	Ref(Ref &&o) noexcept : p(o.p) { o.p = nullptr; }
	Ref &operator=(const Ref &o) { Ref t(o); std::swap(p, t.p); return *this; }
	Ref &operator=(Ref &&o) noexcept { std::swap(p, o.p); return *this; }
	~Ref() { if (p && p->dec()) delete p; }
	T *operator->() const { return p; }
	T &operator*() const { return *p; }
	T *get() const { return p; }
};

// ---- Task[R] -----------------------------------------------------------------------------------------------------------
struct ScopeMark;
struct TaskBase : RcBase {
	ScopeMark *scope = nullptr; // the innermost ScopeMark of the spawning task when it spawned (null: none)
	size_t scope_idx = 0;       // its place in scope->tasks (removal is a swap with the last entry: a scope that holds 100k tasks must not pay a linear erase per task)
	~TaskBase() override;
	ys::Handle h;
	long id = 0;
	std::string name;
	bool joined = false, was_cancelled = false, cancel_requested = false;
	bool late = false;          // started by a task that was cancelled already (by its cleanup)
	long by = 0;                // the task that started it
	bool cur_only = false;      // `current_task()` as a value (N4): a handle that only waits for the task to end (no result, no cancel, never joins its scope)
	std::shared_ptr<ys::WaitList> cur_wl; // woken when that task ends
	std::exception_ptr err;     // the task's own failure (a CancelledError is `was_cancelled`, not an error)
	bool failure_seen = false;  // join() delivered the error
	void settle(int line, int col); // join the OS-level handle once: fills err / was_cancelled; throws CancelledError only when the joiner itself is cancelled
	void scope_end();           // the last handle died: join (cancel first when the scope is unwinding); throws the task's error
};
// A block that holds task handles: `return`, `break` and `continue` that leave it set `early` first, so the handles die by cancelling their task, then joining it.
inline YS_TLS ScopeMark *g_scope_top = nullptr; // the running task's innermost mark (per worker, saved and restored at every task switch)
struct ScopeMark {
	ScopeMark *prev;
	bool early = false;
	int unc = std::uncaught_exceptions();
	std::vector<TaskBase *> tasks;
	std::vector<std::pair<long, std::exception_ptr>> errs; // failures of the tasks whose handles died in this scope (N4): raised together at the scope end, in spawn order
	ScopeMark() : prev(g_scope_top) { g_scope_top = this; }
	ScopeMark(const ScopeMark &) = delete;
	[[noreturn]] void unwind(); // the handler of the block: merge the failures of the tasks that ended while an error unwound the scope into that error (strict_task_rt.cpp)
	void raise_pending(); // one failure: it as it is; several: the VM's AggregateError (strict_task_rt.cpp)
	~ScopeMark() noexcept(false) {
		{
			ys::SchedLock lk_; // a task handle that outlives the block may be released by another worker at the same time
			g_scope_top = prev;
			for (TaskBase *t : tasks) t->scope = nullptr;
		}
		if (!errs.empty() && std::uncaught_exceptions() == unc) raise_pending();
	}
};
inline TaskBase::~TaskBase() {
	ys::SchedLock lk_;
	if (scope) {
		auto &v = scope->tasks;
		TaskBase *last = v.back();
		v.pop_back();
		if (last != this) { v[scope_idx] = last; last->scope_idx = scope_idx; }
	}
}
template <class R> struct TaskSt : TaskBase {
	std::optional<R> val; // the result dies with the task's record, when the last handle goes (N10: nothing keeps it; the VM frees a finished task's record the same way)
};
// a handle of any task (a bare `Task`); Task<R> is the same handle that also knows its result type
class TaskH {
protected:
	TaskBase *s_ = nullptr;
public:
	TaskH() = default;
	explicit TaskH(TaskBase *s) : s_(s) { if (s_) s_->inc(); }
	bool same(const TaskH &o) const { return s_ == o.s_; }
	TaskH(const TaskH &o) : s_(o.s_) { if (s_) s_->inc(); }
	TaskH(TaskH &&o) noexcept : s_(o.s_) { o.s_ = nullptr; }
	TaskH &operator=(const TaskH &o) { TaskH t(o); std::swap(s_, t.s_); return *this; }
	TaskH &operator=(TaskH &&o) noexcept { std::swap(s_, o.s_); return *this; }
	~TaskH() noexcept(false) {
		if (!s_) return;
		TaskBase *s = s_;
		s_ = nullptr;
		if (!s->dec()) return;
		struct Del { TaskBase *s; ~Del() { delete s; } } d{s};
		s->scope_end(); // the scope that owned the last handle ends: join (an unjoined failure is raised here)
	}
	TaskBase *base() const { return s_; }
	Unit join(int line, int col) const;
	bool done() const { return s_->h.done(); }
	void cancel() const {
		ys::SchedLock lk_;
		if (s_->h.done()) return; // it ended before: it was not cancelled
		s_->cancel_requested = true;
		s_->h.cancel();
	}
	void cancel_after(double seconds, int line, int col) const; // 0 clears; a negative or NaN value is a ValueError
	bool timed_out() const { return s_->h.deadline_hit(); } // the deadline fired
	bool cancelled() const { ys::SchedLock lk_; return s_->was_cancelled || s_->cancel_requested; }
	long id() const { return s_->id; }
	const std::string &name() const { return s_->name; }
};
template <class R> class Task : public TaskH {
public:
	typedef R value_type;
	Task() = default;
	explicit Task(TaskSt<R> *s) : TaskH(s) {}
	TaskSt<R> *st() const { return static_cast<TaskSt<R> *>(s_); }
	R join(int line, int col) const;
};
TaskH current_task_handle(); // the running task as a value
ys::Handle spawn_core(std::function<void()> fn, TaskBase *owner, int prio, bool thread = false); // thread: an OS thread of its own when the program has them (ys::spawn_thread)
void set_deadline_secs(long id, double secs);
void error_from(const std::exception_ptr &e, int line, int col); // rethrows e as a ys::Error
// prio: 0 low, 1 normal, 2 high, -1 the spawning task's own level (`spawn f(x) at low`); thread: a `Thread.start` task (named "thread N")
template <class R, bool Crew = false, class F> Task<R> spawn(F f, int /*line*/ = 0, int /*col*/ = 0, int prio = -1, bool thread = false) {
	auto *s = new TaskSt<R>();
	Task<R> keep(s);
	ys::SchedLock lk_;
	s->scope = g_scope_top;
	if (s->scope) { s->scope_idx = s->scope->tasks.size(); s->scope->tasks.push_back(s); }
	s->id = next_task_id();
	s->name = std::string(thread ? "thread " : "task ") + std::to_string(s->id);
	std::function<void()> fn = [s, f = std::move(f)]() mutable {
		try {
			if constexpr (std::is_void_v<decltype(f())>) f();
			else if constexpr (ys::XNeed<R>::value) s->val = ys::xfer(f()); // N7: the result leaves the task as a copy (nothing the task made is shared)
			else s->val = f();
		} catch (const ys::Error &e) {
			if (e.obj && e.obj->ys_xbad()) ys::raise("TaskFailedError", "task '" + s->name + "' failed with " + e.type(), e.line(), e.col()); // the error's object cannot cross
			throw;
		}
	};
	static ys::SpawnSite site(Crew);
	ys::g_site = &site;
	s->h = spawn_core(std::move(fn), s, prio, thread);
	return keep;
}
// `spawn detached<<f(x)>>`: no handle, nothing joins it. A failure is printed to stderr and the program goes on; when main ends the runtime cancels
// what is still running (its `finally` runs) and drains it.
void report_detached(const std::string &name, const std::string &what);
template <class F> void spawn_detached(F f, int = 0, int = 0, int prio = -1, bool thread = false) {
	ys::SchedLock lk_;
	long id = next_task_id();
	std::string name = std::string(thread ? "thread " : "task ") + std::to_string(id);
	auto body = [id, name, f = std::move(f)]() mutable {
		set_id(id, name);
		if (ys::cancel_pending()) return; // main ended before it started
		try {
			f();
		} catch (const ys::Error &e) {
			if (e.is("CancelledError")) return; // cancelled when main ended (its finally has run): nobody asks how it ended
			report_detached(name, e.type() + ": " + e.message());
		} catch (const ys::Cancelled &) {
			return;
		} catch (const std::exception &e) {
			report_detached(name, e.what());
		}
	};
	static ys::SpawnSite site(false);
	ys::g_site = &site;
	ys::Handle h = thread ? ys::spawn_thread(std::move(body), prio) : ys::spawn(std::move(body), prio);
	(void)h; // the handle is dropped: the task runs on by itself
}
inline Unit TaskH::join(int line, int col) const {
	TaskBase *b = s_;
	wait_point();
	b->settle(line, col);
	if (b->was_cancelled && joiner_cut()) raise_cancelled(); // the joiner is cancelled too: there is no result to go on with
	if (b->err) {
		b->failure_seen = true;
		error_from(b->err, line, col);
	}
	return Unit{};
}
inline void TaskH::cancel_after(double seconds, int line, int col) const {
	if (!(seconds >= 0)) ys::raise("ValueError", "cancel_after() takes a number of seconds that is not negative (0 or None clears the deadline)", line, col);
	if (!s_->h.done()) set_deadline_secs(s_->id, seconds); // a finished task never reads it (N10)
	s_->h.cancel_after((int64_t)(std::min(seconds, 4e9) * 1e9));
}
template <class R> R Task<R>::join(int line, int col) const {
	TaskBase *b = s_;
	wait_point();
	b->settle(line, col);
	if (b->was_cancelled && joiner_cut()) raise_cancelled(); // the joiner is cancelled too: there is no result to go on with
	if (b->err) {
		b->failure_seen = true;
		error_from(b->err, line, col);
	}
	if constexpr (std::is_same_v<R, Unit>) return Unit{};
	else {
		if (b->was_cancelled || !st()->val) ys::raise("TaskFailedError", "task '" + b->name + "' was cancelled: it has no result", line, col);
		if constexpr (ys::XNeed<R>::value) return ys::xjoin(*st()->val); // N7: join() twice gives two copies
		else return *st()->val;
	}
}

// ---- Channel[T] ---------------------------------------------------------------------------------------------------------
struct SelWait { // one parked select
	ys::WaitList wl;                // a scheduler-lock list: a channel wakes it from under that channel's lock only
	std::atomic<int> chosen{-2};    // -1: parked, any sender may choose a case of it; >= 0: a sender chose that receive case and filled its slot; -2: it runs and looks for itself
};
struct SelReg { // a case of a select that waits on a channel
	SelWait *w;
	int idx;
	bool is_send;
	std::shared_ptr<void> slot; // recv: the std::optional<T> that takes the value; send: the T it offers
};
struct ChanBase : RcBase {
	// `mu` guards everything below (several workers; docs/concurrency-workers.md, "Per-object locks"); the select lists of `selw` are scheduler-lock lists of the selecting tasks
	ys::ObjLock mu;
	size_t cap = 0;
	bool closed = false;
	ys::WaitList sendq, recvq, ackq;
	std::vector<SelReg> selw; // selects waiting on this channel
	ChanBase() { sendq.olk = recvq.olk = ackq.olk = &mu; }
	void notify() { for (auto &r : selw) ys::wake_all(r.w->wl); }
	void notify_senders(SelWait *but = nullptr) { if (!cap) for (auto &r : selw) if (r.is_send && r.w != but) ys::wake_all(r.w->wl); } // a receiver is about to park on a channel of capacity 0
	bool select_recv_parked() const { for (auto &r : selw) if (!r.is_send && r.w->chosen.load(std::memory_order_acquire) == -1) return true; return false; }

	bool select_send_parked() const { if (!cap) for (auto &r : selw) if (r.is_send && r.w->chosen.load(std::memory_order_acquire) == -1) return true; return false; }
	virtual size_t size() const = 0;
	virtual bool recv_ready() const = 0;
	virtual bool send_ready() const = 0;
};
struct Ls1 { // the one lock of a plain channel operation, for the block calls (the array lives on the caller's stack for as long as the task is parked)
	ys::ObjLock *p;
	ys::ObjLocks ls;
	explicit Ls1(ChanBase &c) : p(&c.mu), ls{&p, 1} {}
	Ls1(const Ls1 &) = delete;
	Ls1 &operator=(const Ls1 &) = delete;
};
template <class T> struct ChanSt : ChanBase {
	std::deque<T> q;
	uint64_t pushed = 0, popped = 0;
	uint64_t ack = 0, voided = 0; // capacity 0: the ticket of the value whose sender waits until it is taken; the ticket that close() took back
	size_t size() const override { return q.size(); }
	// capacity 0: the value nobody took leaves the channel with its sender
	void take_back() { q.pop_back(); popped++; ys::wake_one(sendq); }
	bool recv_ready() const override { return !q.empty() || closed || (!ys::XNeed<T>::value && select_send_parked()); } // (a value that is copied on the way: the sender wakes and hands it over)
	// capacity 0: a parked select that sends here is chosen; what it offers, or null when there is none
	std::shared_ptr<void> claim_select() {
		if (!cap) for (auto &r : selw) {
			int e = -1;
			if (!r.is_send || !r.w->chosen.compare_exchange_strong(e, r.idx)) continue;
			std::shared_ptr<void> v = r.slot;
			ys::wake_all(r.w->wl);
			return v;
		}
		return nullptr;
	}
	bool send_ready() const override { return closed || (cap ? q.size() < cap : (q.empty() && (!recvq.empty() || select_recv_parked()))); }
};
template <class T> class Channel {
	Ref<ChanSt<T>> s_;
public:
	typedef T value_type;
	Channel() = default;
	explicit Channel(int64_t capacity, int line = 0, int col = 0) : s_(new ChanSt<T>()) {
		if (capacity < 0) ys::raise("ValueError", "a Channel capacity is a whole number, 0 or more", line, col);
		s_->cap = (size_t)capacity;
	}
	ChanSt<T> *st() const { return s_.get(); }
	// send: blocks while full; a rendezvous channel (capacity 0) waits until a receiver took the value
	void send(T v, int line = 0, int col = 0) const {
		ChanSt<T> &c = *s_;
		ys::ObjGuard g_(c.mu);
		wait_point();
		Ls1 l_(c);
		for (;;) {
			if (c.closed) raise_closed(false, line, col);
			if (c.q.size() < (c.cap ? c.cap : 1)) break;
			block(c.sendq, l_.ls, "Channel.send", line, col);
		}
		push_(std::move(v), l_, line, col, false, 0);
	}
	void send_t(T v, double seconds, int line, int col) const {
		check_timeout(seconds, line, col);
		if (!send_timeout(std::move(v), seconds, line, col)) raise_timeout("send", seconds, line, col);
	}
	T recv_t(double seconds, int line, int col) const {
		check_timeout(seconds, line, col);
		T tmp{};
		if (!recv_timeout(tmp, seconds, line, col)) raise_timeout("recv", seconds, line, col);
		return tmp;
	}
	bool send_timeout(T v, double seconds, int line, int col) const { // false = timed out
		ChanSt<T> &c = *s_;
		ys::ObjGuard g_(c.mu);
		wait_point();
		Ls1 l_(c);
		int64_t dl = deadline_ns(seconds);
		for (;;) {
			if (c.closed) raise_closed(false, line, col);
			if (c.q.size() < (c.cap ? c.cap : 1)) break;
			if (block_until(c.sendq, l_.ls, std::max(0.0, (double)(dl - ys::now_ns()) / 1e9), "Channel.send", line, col)) return false;
		}
		return push_(std::move(v), l_, line, col, true, dl);
	}
	// the channel is locked and has room: queue the value, wake a receiver; a rendezvous send then waits until it was taken (`timed`: until the deadline `dl`)
	bool push_(T v, Ls1 &l_, int line, int col, bool timed, int64_t dl) const {
		ChanSt<T> &c = *s_;
		const uint64_t ticket = ++c.pushed;
		const bool taken = ys::wake_one(c.recvq); // a receiver already waits: the value is handed over, the sender runs on
		c.q.push_back(std::move(v));
		c.notify();
		if (c.cap || taken) return true;
		c.ack = ticket;
		try {
			while (c.popped < ticket) {
				if (timed) { if (block_until(c.ackq, l_.ls, std::max(0.0, (double)(dl - ys::now_ns()) / 1e9), "Channel.send", line, col) && c.popped < ticket) { c.take_back(); if (c.ack == ticket) c.ack = 0; return false; } }
				else block(c.ackq, l_.ls, "Channel.send", line, col);
			}
		} catch (...) { // cancelled (or a deadlock): nobody received the value, unless it was taken in the same turn
			if (c.popped < ticket) c.take_back();
			if (c.ack == ticket) c.ack = 0;
			throw;
		}
		if (c.ack == ticket) c.ack = 0;
		if (c.voided == ticket) raise_closed(false, line, col);
		return true;
	}
	T take_() const { // the channel is locked and the queue is not empty
		ys::g_msgs++;
		ChanSt<T> &c = *s_;
		T v = std::move(c.q.front());
		c.q.pop_front();
		c.popped++;
		ys::wake_one(c.sendq);
		ys::wake_all(c.ackq);
		c.notify();
		return v;
	}
	// the select's cases: every channel of the select is locked, and the case was ready (a send case on a rendezvous channel has a receiver waiting, so it never waits for the ack)
	T recv_locked(int line = 0, int col = 0) const {
		ChanSt<T> &c = *s_;
		if (!c.q.empty()) return take_();
		if constexpr (!ys::XNeed<T>::value) if (!c.closed) if (auto v = c.claim_select()) return *static_cast<T *>(v.get());
		raise_closed(true, line, col);
	}
	bool send_locked(T &v, int line = 0, int col = 0) const { // false: no room and nobody waits for the value (v is untouched)
		ChanSt<T> &c = *s_;
		if (c.closed) raise_closed(false, line, col);
		if (c.cap) {
			if (c.q.size() >= c.cap) return false;
			ys::wake_one(c.recvq);
		} else {
			if (!c.q.empty()) return false;
			if (!ys::wake_one(c.recvq)) { // no receiver waits: a select that waits to receive here takes the value at once
				for (auto &r : c.selw) {
					int e = -1;
					if (r.is_send || !r.w->chosen.compare_exchange_strong(e, r.idx)) continue;
					static_cast<std::optional<T> *>(r.slot.get())->emplace(std::move(v)); // the select reads it after it has taken this channel's lock again
					ys::wake_all(r.w->wl);
					return true;
				}
				return false;
			}
		}
		c.q.push_back(std::move(v));
		++c.pushed;
		c.notify();
		return true;
	}
	std::optional<T> recv_or_end(int line = 0, int col = 0) const { // `for v in ch`: nullopt when the channel is closed and empty
		ChanSt<T> &c = *s_;
		ys::ObjGuard g_(c.mu);
		wait_point();
		Ls1 l_(c);
		for (;;) {
			if (!c.q.empty()) return take_();
			if (c.closed) return std::nullopt;
			c.notify_senders();
			block(c.recvq, l_.ls, "Channel.recv", line, col);
		}
	}
	T recv(int line = 0, int col = 0) const {
		ChanSt<T> &c = *s_;
		ys::ObjGuard g_(c.mu);
		wait_point();
		Ls1 l_(c);
		for (;;) {
			if (!c.q.empty()) return take_();
			if (c.closed) raise_closed(true, line, col);
			c.notify_senders();
			block(c.recvq, l_.ls, "Channel.recv", line, col);
		}
	}
	bool recv_timeout(T &out, double seconds, int line, int col) const { // false = timed out
		ChanSt<T> &c = *s_;
		ys::ObjGuard g_(c.mu);
		wait_point();
		Ls1 l_(c);
		int64_t dl = deadline_ns(seconds);
		for (;;) {
			if (!c.q.empty()) { out = take_(); return true; }
			if (c.closed) raise_closed(true, line, col);
			c.notify_senders();
			if (block_until(c.recvq, l_.ls, std::max(0.0, (double)(dl - ys::now_ns()) / 1e9), "Channel.recv", line, col)) return false;
		}
	}
	bool try_send(T v, int line = 0, int col = 0) const {
		ChanSt<T> &c = *s_;
		ys::ObjGuard g_(c.mu);
		wait_point();
		return send_locked(v, line, col);
	}
	T try_recv(int line = 0, int col = 0) const {
		ChanSt<T> &c = *s_;
		ys::ObjGuard g_(c.mu);
		wait_point();
		if (!c.q.empty()) return take_();
		if (c.closed) raise_closed(true, line, col);
		if (auto v = c.claim_select()) { if constexpr (ys::XNeed<T>::value) return ys::xfer(*static_cast<T *>(v.get())); else return *static_cast<T *>(v.get()); }
		ys::raise("EmptyContainerError", "channel is empty", line, col);
	}
	void close() const {
		ChanSt<T> &c = *s_;
		ys::ObjGuard g_(c.mu);
		c.closed = true;
		if (c.ack && c.popped < c.ack) { // the value of a sender that still waits for a receiver goes back: that send fails
			c.voided = c.popped = c.ack;
			c.q.clear();
		}
		ys::wake_all(c.sendq);
		ys::wake_all(c.recvq);
		ys::wake_all(c.ackq);
		c.notify();
	}
	bool is_closed() const { ys::ObjGuard g_(s_->mu); return s_->closed; }
	int64_t len() const { ys::ObjGuard g_(s_->mu); return s_->cap ? (int64_t)s_->q.size() : 0; }
	int64_t capacity() const { return (int64_t)s_->cap; }
};

// ---- select ---------------------------------------------------------------------------------------------------------------
// Cases are registered in text order. recv cases hold a thunk that takes a value into the binding, send cases a thunk that sends.
struct SelCase {
	ChanBase *ch;
	bool is_send;
	std::function<bool(int, int)> fire; // (line, column) runs when the case is chosen (the channel is ready); false: a send that found no receiver after all
	std::shared_ptr<void> slot; // recv: the received value (std::optional<T>), send: the value to send (T)
	std::function<void()> prep; // send of a kind that is copied on the way (N10): makes the copy, run with NO channel lock held (its `__copy__` hook may use any channel); empty: nothing to copy
	bool prepped = false;
};
class Select {
	std::vector<SelCase> cases_;
	bool has_else_, has_after_;
	double after_;
public:
	Select(bool has_else, bool has_after, double after) : has_else_(has_else), has_after_(has_after), after_(after) {}
	Select(const Select &) = delete;
	Select(Select &&) = default;
	template <class T> void recv(const Channel<T> &c) {
		auto slot = std::make_shared<std::optional<T>>();
		Channel<T> ch = c;
		cases_.push_back({c.st(), false, [ch, slot](int l, int k) mutable { *slot = ch.recv_locked(l, k); return true; }, slot});
	}
	template <class T> void send(const Channel<T> &c, T v) { // evaluated once; copied into the channel only when the case is chosen
		auto slot = std::make_shared<T>(std::move(v));
		Channel<T> ch = c;
		if constexpr (ys::XNeed<T>::value) { // N7 / N10: the copy is made when the case is chosen, after the locks were given back (Select::wait), and the send moves it in
			auto cp = std::make_shared<std::optional<T>>();
			cases_.push_back({c.st(), true, [ch, cp](int l, int k) mutable { return ch.send_locked(**cp, l, k); }, slot, [slot, cp]() { *cp = ys::xfer(*slot); }});
		} else cases_.push_back({c.st(), true, [ch, slot](int l, int k) mutable { return ch.send_locked(*slot, l, k); }, slot});
	}
	template <class T> T value(size_t i) { return **static_cast<std::optional<T> *>(cases_[i].slot.get()); }
	int wait(int line, int col); // the index of the case to run, or cases.size() for else / after
};

// ---- Mutex[T] / Atomic[T] -------------------------------------------------------------------------------------------------
struct MutexBase : RcBase {
	// Several workers: an uncontended lock / unlock is one atomic operation each and takes no lock (docs/concurrency-workers.md, "Per-object locks"). `waiters` counts the tasks inside
	// lock_slow(); unlock() takes the scheduler lock only when it is not 0. `q` is a scheduler-lock list.
	std::atomic<bool> locked{false};
	std::atomic<void *> owner{nullptr}; // the Info of the holder (null for an instant after a fast lock, and when free)
	std::atomic<int> waiters{0};
	ys::WaitList q;
	void lock(int line, int col);
	void lock_slow(int line, int col);
	void unlock();
};
template <class T> struct MutexSt : MutexBase {
	T val;
	explicit MutexSt(T v) : val(std::move(v)) {}
};
template <class T> class Mutex {
	Ref<MutexSt<T>> s_;
public:
	Mutex() = default;
	explicit Mutex(T v) : s_(new MutexSt<T>(std::move(v))) {}
	MutexSt<T> *st() const { return s_.get(); }
};
template <class T> class Guard { // `let g = m.lock()`: g refers to the value, the scope's end unlocks
	Ref<MutexSt<T>> s_;
public:
	Guard(const Mutex<T> &m, int line, int col) : s_(m.st()) { wait_point(); s_->lock(line, col); }
	Guard(const Guard &) = delete;
	Guard &operator=(const Guard &) = delete;
	~Guard() { s_->unlock(); }
	T &ref() { return s_->val; }
};
template <class T> T lock_copy(const Mutex<T> &m, int line, int col) { Guard<T> g(m, line, col); if constexpr (ys::XNeed<T>::value) return ys::xfer(g.ref()); else return g.ref(); }

template <class T> struct AtomicSt : RcBase {
	std::atomic<T> v;
	explicit AtomicSt(T x) : v(x) {}
};
template <class T> class Atomic { // lock free: std::atomic, sequentially consistent
	Ref<AtomicSt<T>> s_;
public:
	Atomic() = default;
	explicit Atomic(T v) : s_(new AtomicSt<T>(v)) {}
	AtomicSt<T> *st() const { return s_.get(); }
	T load() const { sync(); return s_->v.load(); }
	void store(T v) const { sync(); s_->v.store(v); }
	T exchange(T v) const { sync(); return s_->v.exchange(v); }
	bool compare_exchange(T old, T nv) const { sync(); return s_->v.compare_exchange_strong(old, nv); }
	// `ty`: the element type as the program names it (int and int64 are one C++ type)
	T add(T d, int line, int col, const char *ty = nullptr) const { return (T)(fetch_add(d, line, col, ty, "add") + d); }
	T sub(T d, int line, int col, const char *ty = nullptr) const { return (T)(fetch_sub(d, line, col, ty, "sub") - d); }
	T wrapping_add(T d) const { sync(); return (T)(s_->v.fetch_add(d) + d); }
	T wrapping_sub(T d) const { sync(); return (T)(s_->v.fetch_sub(d) - d); }
	T fetch_add(T d, int line, int col, const char *ty = nullptr, const char *op = "fetch_add") const {
		sync();
		T o = s_->v.load();
		for (;;) {
			T r;
			if (__builtin_add_overflow(o, d, &r)) ovf(op, "add", ty, line, col);
			if (s_->v.compare_exchange_weak(o, r)) return o;
		}
	}
	T fetch_sub(T d, int line, int col, const char *ty = nullptr, const char *op = "fetch_sub") const {
		sync();
		T o = s_->v.load();
		for (;;) {
			T r;
			if (__builtin_sub_overflow(o, d, &r)) ovf(op, "sub", ty, line, col);
			if (s_->v.compare_exchange_weak(o, r)) return o;
		}
	}
private:
	[[noreturn]] static void ovf(const char *op, const char *wrap, const char *ty, int line, int col) {
		const std::string t = ty ? ty : std::is_same<T, long long>::value ? "int" : (std::is_signed<T>::value ? "int" : "uint") + std::to_string(sizeof(T) * 8);
		ys::raise("OverflowError", std::string("Atomic ") + op + ": the result does not fit " + t + " (use wrapping_" + wrap + " to wrap)", line, col);
	}
};

// ---- RwLock[T]: many readers or one writer; a reader that arrives while a writer waits queues behind it; no upgrade -----------------------------
struct RwBase : RcBase {
	void *writer = nullptr;       // the Info of the task that holds the write guard
	std::vector<void *> readers;  // the Infos of the tasks that hold a read guard (one entry per guard)
	struct Waiter { void *who; bool write; ys::WaitList wl; bool granted = false; };
	std::deque<Waiter *> waitq;
	void acquire(bool write, int line, int col);
	void release(bool write);
	void pump();
};
template <class T> struct RwSt : RwBase {
	T val;
	explicit RwSt(T v) : val(std::move(v)) {}
};
template <class T> class RwLock {
	Ref<RwSt<T>> s_;
public:
	RwLock() = default;
	explicit RwLock(T v) : s_(new RwSt<T>(std::move(v))) {}
	RwSt<T> *st() const { return s_.get(); }
};
template <class T> class ReadGuard { // `let r = rw.read()`: r is a const view, the scope's end unlocks
	Ref<RwSt<T>> s_;
public:
	ReadGuard(const RwLock<T> &m, int line, int col) : s_(m.st()) { wait_point(); s_->acquire(false, line, col); }
	ReadGuard(const ReadGuard &) = delete;
	ReadGuard &operator=(const ReadGuard &) = delete;
	~ReadGuard() { s_->release(false); }
	const T &ref() { return s_->val; }
};
template <class T> class WriteGuard {
	Ref<RwSt<T>> s_;
public:
	WriteGuard(const RwLock<T> &m, int line, int col) : s_(m.st()) { wait_point(); s_->acquire(true, line, col); }
	WriteGuard(const WriteGuard &) = delete;
	WriteGuard &operator=(const WriteGuard &) = delete;
	~WriteGuard() { s_->release(true); }
	T &ref() { return s_->val; }
};
template <class T> T read_copy(const RwLock<T> &m, int line, int col) { ReadGuard<T> g(m, line, col); if constexpr (ys::XNeed<T>::value) return ys::xfer(g.ref()); else return g.ref(); }
template <class T> T write_copy(const RwLock<T> &m, int line, int col) { WriteGuard<T> g(m, line, col); if constexpr (ys::XNeed<T>::value) return ys::xfer(g.ref()); else return g.ref(); }

// ---- Task.each / Task.map / Task.fold ---------------------------------------------------------------------------------------------------------------
// One worker (or called outside a task): a plain loop in the calling task. Several workers: the list is cut into one chunk per worker, each chunk is a task of its own that the
// calling task joins before it returns (an idle worker takes a chunk only after it waited a while unstarted, so a cheap function never leaves the worker, docs/concurrency-workers.md).
// Elements are flat (int, float, bool) and read only; the function is copied per chunk (only a function the emitter marked `pure`, a lambda with no captures, or a trivially copyable closure is split; else the loop stays serial). `fold` needs `combine` associative with `init` as its identity (docs/concurrency.md).
// The first failing chunk (in order) raises; the others are cancelled and awaited first (they borrow `items`).
inline void task_join_chunks(std::vector<ys::Handle> &hs) {
	std::exception_ptr first;
	ys::ShieldState old;
	for (size_t i = 0; i < hs.size(); i++) {
		try {
			hs[i].join();
		} catch (...) {
			if (!first) {
				first = std::current_exception();
				for (size_t k = i + 1; k < hs.size(); k++) hs[k].cancel();
				old = ys::set_shield({true}); // the rest must finish: they read `items` of this frame
			}
		}
	}
	if (first) {
		ys::set_shield(old);
		std::rethrow_exception(first);
	}
}
// shortcut: only a `pure` function (a lambda with no captures) or a trivially copyable closure is split: copying anything else may share reference counts that are not atomic; widen when those are audited
template <class F> size_t task_chunks(size_t n, bool pure) { return (!(pure || std::is_trivially_copyable<F>::value) || ys::workers() <= 1 || n < 2 || !ys::in_task()) ? 1 : std::min<size_t>((size_t)ys::workers(), n); }
template <class V, class F> void task_each(const std::vector<V> &items, F f, bool pure = false) {
	const size_t n = items.size(), chunks = task_chunks<F>(n, pure);
	if (chunks == 1) { for (const V &x : items) f(x); return; }
	std::vector<ys::Handle> hs;
	for (size_t c = 0; c < chunks; c++) {
		const size_t lo = n * c / chunks, hi = n * (c + 1) / chunks;
		hs.push_back(ys::spawn([&items, f, lo, hi]() mutable { for (size_t i = lo; i < hi; i++) { f(items[i]); ys::chunk_poll(); } }));
	}
	task_join_chunks(hs);
}
template <class R, class V, class F> std::vector<R> task_map(const std::vector<V> &items, F f, bool pure = false) {
	const size_t n = items.size(), chunks = task_chunks<F>(n, pure);
	std::vector<R> out;
	out.reserve(n);
	if (chunks == 1) { for (const V &x : items) out.push_back(f(x)); return out; }
	std::vector<std::vector<R>> parts(chunks); // one vector per chunk: neighbouring elements (std::vector<bool> bits) are never written by two workers
	std::vector<ys::Handle> hs;
	for (size_t c = 0; c < chunks; c++) {
		const size_t lo = n * c / chunks, hi = n * (c + 1) / chunks;
		hs.push_back(ys::spawn([&items, &part = parts[c], f, lo, hi]() mutable { part.reserve(hi - lo); for (size_t i = lo; i < hi; i++) { part.push_back(f(items[i])); ys::chunk_poll(); } }));
	}
	task_join_chunks(hs);
	for (auto &p : parts) out.insert(out.end(), p.begin(), p.end());
	return out;
}
template <class A, class V, class F, class G> A task_fold(const std::vector<V> &items, A init, F f, G combine, bool pure = false) {
	// The chunks are folded from `init` and their partial results combined in order, which equals the sequential fold when `combine` is associative and `init` is its identity (or at least
	// combine(init, init) === init, which is checked below). A float accumulator is never split (re-association changes rounding: the result must equal the VM's), nor is a fold whose `init`
	// is not such an element (a sum that starts at 100): both run the plain loop. The check calls `combine` once; an error in it only means "do not split".
	const size_t n = items.size();
	size_t chunks = 1;
	if constexpr (std::is_integral<A>::value || std::is_same<A, std::string>::value) {
		chunks = task_chunks<F>(n, pure);
		if (chunks > 1) {
			try {
				if (!(combine(init, init) == init)) chunks = 1;
			} catch (...) {
				chunks = 1;
			}
		}
	}
	if (chunks == 1) { // the combine function is only checked: with one chunk it is never called
		A acc = std::move(init);
		for (const V &x : items) acc = f(acc, x);
		return acc;
	}
	std::vector<std::optional<A>> parts(chunks);
	std::vector<ys::Handle> hs;
	for (size_t c = 0; c < chunks; c++) {
		const size_t lo = n * c / chunks, hi = n * (c + 1) / chunks;
		hs.push_back(ys::spawn([&items, &part = parts[c], init, f, lo, hi]() mutable {
			A acc = init;
			for (size_t i = lo; i < hi; i++) { acc = f(acc, items[i]); ys::chunk_poll(); }
			part = std::move(acc);
		}));
	}
	task_join_chunks(hs);
	A acc = std::move(*parts[0]);
	for (size_t c = 1; c < chunks; c++) acc = combine(acc, *parts[c]);
	return acc;
}


// N10: Task.each / map / fold over a list of strings, objects, tuples or nested lists (the VM's plain loop, `eachItems`): the list is copied once as a transfer (a hooked object runs `__copy__` once; nothing
// is copied when no element needs it), each element goes to the function read-only, every result leaves as a transfer. `split`: the elements are lists or texts without objects and nothing in the program
// has a destructor or a copy hook: then every chunk copies its own elements (reading a list touches no count) and hands over what it made.
template <class X> inline const X &task_elem(const X &x) { return x; }
template <class X> inline const X &task_elem(const ys::Cp<X> &x) { return *x; }
template <class T, class R> inline void task_put(std::vector<ys::Cp<T>> &v, R &&r) { v.push_back(ys::mkcell<T>(ys::xfer(std::forward<R>(r)))); }
template <class S, class R> inline void task_put(std::vector<S> &v, R &&r) { v.push_back(ys::xfer(std::forward<R>(r))); }
template <class C> inline C task_items(const C &items) { if constexpr (ys::XNeed<C>::value) return ys::xfer(items); else return items; }
template <class F, class Body> bool task_split(size_t n, bool split, Body body) { // body(chunk, lo, hi) in a task per chunk; false: not worth it, or one worker
	const size_t chunks = split ? task_chunks<F>(n, true) : 1;
	if (chunks == 1) return false;
	std::vector<ys::Handle> hs;
	for (size_t c = 0; c < chunks; c++) {
		const size_t lo = n * c / chunks, hi = n * (c + 1) / chunks;
		hs.push_back(ys::spawn([body, c, lo, hi]() mutable { body(c, lo, hi); }));
	}
	task_join_chunks(hs);
	return true;
}
template <class C, class F> void task_each_g(const C &items0, F f, bool split = false) {
	if (task_split<F>(items0.size(), split, [&items0, f](size_t, size_t lo, size_t hi) mutable { for (size_t i = lo; i < hi; i++) { const auto x = ys::xfer(task_elem(items0[i])); f(x); ys::chunk_poll(); } })) return;
	const C items = task_items(items0);
	for (const auto &x : items) { tick(); f(task_elem(x)); }
}
template <class RT, class C, class F> RT task_map_g(const C &items0, F f, bool split = false) {
	using Part = std::vector<typename RT::value_type>;
	RT out;
	std::vector<Part> parts(split ? (size_t)std::max(1, ys::workers()) : 0);
	if (task_split<F>(items0.size(), split, [&items0, &parts, f](size_t c, size_t lo, size_t hi) mutable {
		Part part;
		part.reserve(hi - lo);
		for (size_t i = lo; i < hi; i++) { const auto x = ys::xfer(task_elem(items0[i])); task_put(part, f(x)); ys::chunk_poll(); }
		parts[c] = std::move(part);
	})) {
		out.reserve(items0.size());
		for (Part &p : parts) for (auto &&e : p) static_cast<Part &>(out).push_back(std::move(e));
		return out;
	}
	const C items = task_items(items0);
	out.reserve(items.size());
	for (const auto &x : items) { tick(); task_put(static_cast<std::vector<typename RT::value_type> &>(out), f(task_elem(x))); }
	return out;
}
template <class A, class C, class F, class G> A task_fold_g(const C &items0, A init, F f, G, bool = false) {
	const C items = task_items(items0);
	A acc = std::move(init);
	for (const auto &x : items) { tick(); acc = f(acc, task_elem(x)); }
	return acc;
}

struct Shield { // the body of a `finally` or a `catch CancelledError`: waits are not cancelled in it (bounded by --cleanup-grace)
	const bool was = shield_begin(); // a cleanup inside a cleanup does not end the outer one
	~Shield() { if (!was) shield_end(); }
};

// handles held in a field of an object: `===` of two such objects compares them as the VM does (two mutexes, channels, atomics or rwlocks are always equal, two tasks only when they are the same task)
template <class T> inline bool feq(const Mutex<T> &, const Mutex<T> &) { return true; }
template <class T> inline bool feq(const Channel<T> &, const Channel<T> &) { return true; }
template <class T> inline bool feq(const Atomic<T> &, const Atomic<T> &) { return true; }
template <class T> inline bool feq(const RwLock<T> &, const RwLock<T> &) { return true; }
template <class R> inline bool feq(const Task<R> &a, const Task<R> &b) { return a.same(b); }
inline bool feq(const TaskH &a, const TaskH &b) { return a.same(b); }
template <class T> inline bool utruthy_x(const Mutex<T> &) { return true; }
template <class T> inline bool utruthy_x(const Channel<T> &) { return true; }
template <class T> inline bool utruthy_x(const Atomic<T> &) { return true; }
template <class T> inline bool utruthy_x(const RwLock<T> &) { return true; }
template <class R> inline bool utruthy_x(const Task<R> &) { return true; }

} // namespace tk
using tk::feq;
using tk::utruthy_x; // (ADL finds them for a list of handles; this line is for the qualified `ys::feq` of the generated code)
} // namespace ys
