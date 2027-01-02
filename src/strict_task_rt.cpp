// Native tasks of `#mode=strict` programs: the part of include/ylang/strict_task.hpp that is not a template. Empty where there are no native tasks (task_platform.hpp).
#include "ylang/task_platform.hpp"
#ifdef YS_NATIVE_TASKS
#include "ylang/strict_task.hpp"
#include "ylang/conc_hook.hpp"
namespace ys::bridge { void gc_off(); }
#ifdef _WIN32
#include <winsock2.h>
#else
#include <poll.h>
#include <sys/mman.h>
#endif
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <thread>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <mutex>

namespace ys {
namespace tk {
namespace {

struct Info { // what the DeadlockError text and CancelledError need to know about the running task
	long id = 0;
	std::string name = "main";
	int thr_id = 0;       // the Thread.start thread this task belongs to (its own, or the one that spawned it): ThreadAffinityError; 0 and "main" outside one
	std::string thr_name;
	std::atomic<const char *> what{nullptr}; // atomics: a plain channel wait writes them without the scheduler lock
	std::atomic<int> line{0};
	std::atomic<bool> blocked{false};
	bool shielded = false;    // a finally block, a handler of a CancelledError or a __destruct__ runs
	bool cancel_seen = false; // the cancellation has been raised in the task at least once
	std::vector<bool> dtors; // one per __destruct__ that runs: was the task shielded when it began?
	std::string deadlock_msg;
	ys::Task *tp = nullptr;
	std::shared_ptr<ys::WaitList> endwl = std::make_shared<ys::WaitList>(); // joiners of a `current_task()` handle park here
	long wait_id = 0; // the id of the joined task when it has not started yet (no Info): the deadlock search resolves it later
	Info *wait_on = nullptr; // the task (join) or the holder (lock) this one waits for
	bool wait_is_lock = false;
	MutexBase *wait_mx = nullptr; // the Mutex / RwLock this one waits for: its holders change at every hand-off, so they are read when needed
	RwBase *wait_rw = nullptr;
	Info();
	~Info();
};
std::set<Info *> &infos() { static std::set<Info *> s; return s; }
Info::Info() { ys::SchedLock lk_; tp = ys::current_task_ptr(); infos().insert(this); }
Info::~Info() { // a joiner that has not run again since this task ended still points at it: forget the pointer, a deadlock search would read freed memory
	ys::SchedLock lk_;
	infos().erase(this);
	ys::wake_all(*endwl);
	for (Info *o : infos()) if (o->wait_on == this) o->wait_on = nullptr;
}
ys::TaskLocal<Info> g_info;
Info &me() { return g_info.get(); }

// the tasks a blocked task waits for: the joined task, the holder of a Mutex, the holders of a RwLock
void targets(Info *w, std::vector<Info *> &out) {
	if (w->wait_mx) { if (w->wait_mx->locked.load() && w->wait_mx->owner.load()) out.push_back(static_cast<Info *>(w->wait_mx->owner.load())); }
	else if (w->wait_rw) {
		if (w->wait_rw->writer) out.push_back(static_cast<Info *>(w->wait_rw->writer));
		else for (void *r : w->wait_rw->readers) out.push_back(static_cast<Info *>(r));
	} else if (w->wait_on) out.push_back(w->wait_on);
	else if (w->wait_id) { for (Info *x : infos()) if (x->id == w->wait_id) out.push_back(x); }
}
std::map<long, double> g_dl_secs; // cancel_after seconds per task id, for the DeadlineError text

// ---- priorities (docs/concurrency.md, "Concurrency 1.1 API"). The level of a task is the maximum of its own and of every blocked task that waits for
// something it holds; recomputed when a wait ends or a lock changes hands. Nothing here runs in a program that never spawned a task `at` a level.
void prio_raise(Info *x, int p, int depth = 0) {
	if (!x->tp || ys::task_prio(x->tp) >= p || depth > 1024) return;
	ys::set_task_prio(x->tp, p);
	if (x->blocked) {
		std::vector<Info *> tg;
		targets(x, tg);
		for (Info *y : tg) prio_raise(y, p, depth + 1);
	}
}
void prio_recompute(Info *x, int depth = 0) {
	if (!x->tp || depth > 1024) return;
	int want = ys::task_base_prio(x->tp);
	std::vector<Info *> tg;
	for (Info *w : infos()) {
		if (!w->blocked || !w->tp || ys::task_prio(w->tp) <= want) continue;
		tg.clear();
		targets(w, tg);
		if (std::find(tg.begin(), tg.end(), x) != tg.end()) want = ys::task_prio(w->tp);
	}
	int cur = ys::task_prio(x->tp);
	if (want == cur) return;
	ys::set_task_prio(x->tp, want);
	if (x->blocked) {
		tg.clear();
		targets(x, tg);
		for (Info *y : tg) { if (want > cur) prio_raise(y, want, depth + 1); else prio_recompute(y, depth + 1); }
	}
}

}
namespace {
std::atomic<long> g_next_id{0};
double g_grace = 5.0;
thread_local uint64_t g_rng = 0x9E3779B97F4A7C15ull; // per worker (the select's random choice); seeded under --deterministic, which runs one worker
bool g_det = false;

std::string num(double d) {
	char b[64];
	snprintf(b, sizeof b, "%g", d);
	return b;
}

// ---- per-task copies of strict_rt's globals ---------------------------------------------------------------------------
struct Saved {
	int frames = 0;
	bool small = false;
	char *floor = nullptr;
	std::vector<const std::vector<const char *> *> tries;
	ScopeMark *scope = nullptr;
	// strict_rt's depth counters (thread_local ints, plain loads and stores): per task, so a task that blocks inside a `__display__` or a deep `$` copy does not leak them.
	// The two vectors of copy-hook / equality bookkeeping (hk_stack, OeqGuard::active) are not switched: that would cost every task switch (measured +20 percent on a channel ping-pong)
	int disp = 0, nest = 0;
};
thread_local Saved g_sched; // the worker thread's own scheduler-side values while one of its tasks runs
bool g_first = true;     // the first task entered on worker 0 is the root: it runs on the big main stack
void load(Saved &s) {
	ys::frames_left = s.frames;
	ys::small_stack = s.small;
	ys::stack_floor = s.floor;
	ys::try_regs.swap(s.tries);
	g_scope_top = s.scope;
	ys::disp_depth = s.disp;
	ys::nest_depth = s.nest;
}
void store(Saved &s) {
	s.frames = ys::frames_left;
	s.small = ys::small_stack;
	s.floor = ys::stack_floor;
	ys::try_regs.swap(s.tries);
	s.scope = g_scope_top;
	s.disp = ys::disp_depth;
	s.nest = ys::nest_depth;
}
void hook_enter(void *&st) {
	store(g_sched); // the scheduler's own values wait while the task runs (store/load swap try_regs)
	if (!st) {
		auto *n = new Saved();
		n->frames = (int)ys::max_depth - 1;
		n->floor = ys::g_stack_limit;
		if (ys::current_worker() == 0 && g_first) g_first = false;
		else n->small = true; // a task: 64 KB
		st = n;
	}
	load(*static_cast<Saved *>(st));
}
void hook_leave(void *&st) {
	store(*static_cast<Saved *>(st));
	load(g_sched);
}
void hook_destroy(void *&st) {
	delete static_cast<Saved *>(st);
	st = nullptr;
}
const ys::ContextHooks kHooks = {hook_enter, hook_leave, hook_destroy};

std::string blocked_list() {
	std::vector<Info *> v;
	for (Info *i : infos())
		if (i->blocked) v.push_back(i);
	std::sort(v.begin(), v.end(), [](Info *a, Info *b) { return a->id < b->id; });
	std::string r;
	for (Info *i : v) r += (r.empty() ? "" : "; ") + i->name + " (line " + std::to_string(ys::shown_line(i->line.load())) + ") in " + i->what.load();
	return r;
}
bool on_quiesce() {
	Info *victim = nullptr;
	for (Info *i : infos())
		if (i->blocked && (!victim || (victim->id != 0 && (i->id == 0 || i->id < victim->id)))) victim = i;
	if (!victim) return false;
	victim->deadlock_msg = "all tasks are blocked and no timer, I/O or thread can wake them: " + blocked_list();
	ys::wake_task(victim->tp);
	return true;
}

void after_wake(Info &i, int line, int col) {
	i.blocked = false;
	if (!i.deadlock_msg.empty()) {
		std::string m = std::move(i.deadlock_msg);
		i.deadlock_msg.clear();
		ys::raise("DeadlockError", m, line, col);
	}
}
[[noreturn]] void wait_cut(const char *what, int line) { // the runtime ended a wait: the task is cancelled, or the time for its cleanup is over
	Info &i = me();
	if (!i.shielded) raise_cancelled();
	i.shielded = false;
	ys::set_shield({});
	ys::raise("CancelledError", "cleanup did not finish within " + num(g_grace) + " s: task '" + i.name + "' is blocked in " + what, line, 0);
}
bool wait_core(ys::WaitList &wl, bool timed, double secs, const char *what, int line, int col, const ys::ObjLocks *ls = nullptr) {
	// A wait on a Channel's list (`ls`): the object locks are held and no scheduler lock is needed here, the fields of Info below are only read by others under it when this task is not
	// running (a deadlock search runs when every worker is idle; the cycle search reads `blocked`, which is atomic). Every other wait takes the scheduler lock for its whole length (a park drops it and takes it again).
	ys::SchedLock lk_(ls == nullptr);
	Info &i = me();
	i.what.store(what, std::memory_order_relaxed);
	i.line.store(line, std::memory_order_relaxed);
	i.blocked.store(true, std::memory_order_release);
	bool to = false;
	std::vector<Info *> tg;
	if (ys::g_prio_used && i.tp) {
		ys::SchedLock pl_;
		targets(&i, tg);
		for (Info *y : tg) prio_raise(y, ys::task_prio(i.tp));
	}
	struct Lower { // this wait is over (woken, timed out, cancelled): what the holders held for it ends
		std::vector<Info *> &tg;
		~Lower() { if (!tg.empty()) { ys::SchedLock l_; for (Info *y : tg) if (infos().count(y) && y->tp && ys::task_prio(y->tp) > ys::task_base_prio(y->tp)) prio_recompute(y); } }
	} lower{tg};
	try {
		if (timed) to = ls ? ys::block_on_until_ols(wl, *ls, deadline_ns(secs)) : ys::block_on_until(wl, deadline_ns(secs));
		else if (ls) ys::block_on_ols(wl, *ls);
		else ys::block_on(wl);
	} catch (const ys::Cancelled &) {
		i.blocked = false;
		wait_cut(what, line);
	}
	after_wake(i, line, col);
	return to;
}

} // namespace

void raise_cancelled() {
	ys::SchedLock lk_;
	Info &i = me();
	i.cancel_seen = true;
	if (ys::task_deadline_hit(i.tp)) {
		auto it = g_dl_secs.find(i.id);
		ys::raise("DeadlineError", "task '" + i.name + "' hit its deadline (cancel_after " + num(it == g_dl_secs.end() ? 0 : it->second) + " s)", 0, 0);
	}
	ys::raise("CancelledError", "task '" + i.name + "' was cancelled", 0, 0);
}
void set_deadline_secs(long id, double secs) { ys::SchedLock lk_; g_dl_secs[id] = secs; }
int64_t deadline_ns(double seconds) { return ys::now_ns() + (seconds < 4e9 ? (int64_t)(seconds * 1e9) : INT64_MAX / 2); }
void raise_timeout(const char *what, double seconds, int line, int col) { ys::raise("TimeoutError", std::string(what) + " timed out after " + num(seconds) + " seconds", line, col); }
long current_id() { return me().id; }
void raise_closed(bool empty, int line, int col) { ys::raise("ClosedError", empty ? "channel is closed and empty" : "channel is closed", line, col); }
void block(ys::WaitList &wl, const char *what, int line, int col) { wait_core(wl, false, 0, what, line, col); }
bool block_until(ys::WaitList &wl, double seconds, const char *what, int line, int col) { return wait_core(wl, true, seconds, what, line, col); }
void block(ys::WaitList &wl, const ys::ObjLocks &ls, const char *what, int line, int col) { wait_core(wl, false, 0, what, line, col, &ls); }
bool block_until(ys::WaitList &wl, const ys::ObjLocks &ls, double seconds, const char *what, int line, int col) { return wait_core(wl, true, seconds, what, line, col, &ls); }
void sleep_s(double seconds, int line, int col) {
	if (!(seconds >= 0)) ys::raise("ValueError", "sleep() takes a number of seconds that is not negative", line, col);
	sync();
	if (seconds == 0) { yield_(line, col); return; }
	ys::WaitList w;
	wait_core(w, true, seconds, "sleep", line, col);
}
void yield_(int line, int col) {
	try { ys::yield(); } catch (const ys::Cancelled &) { wait_cut("cleanup", 0); }
	(void)line; (void)col;
}
void tick_slow() {
	try { ys::tick_slow(); } catch (const ys::Cancelled &) { wait_cut("cleanup", 0); }
}
void sync() { ys::sync_point(); }
void wait_point() {
	if (ys::cancel_due()) wait_cut("cleanup", 0);
	ys::sync_point();
}
uint64_t rnd() {
	g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17;
	return g_rng;
}
bool shield_begin() {
	Info &i = me();
	if (i.shielded) return true;
	i.shielded = true;
	ys::set_shield({true, (int64_t)(g_grace * 1e9)});
	return false;
}
void shield_end() {
	Info &i = me();
	if (!i.shielded) return; // the grace time ran out
	i.shielded = false;
	ys::set_shield({});
	if (ys::cancel_pending() && !i.cancel_seen) ys::g_budget = 0; // cancelled during the cleanup: raised at the next wait or loop turn
}
bool joiner_cut() { return ys::cancel_pending() && !me().shielded; }
// ys::dtor_hook, and g_concDestructor for the objects of a C++ library: a __destruct__ may wait in a cancelled task, as a finally block may
static void destructor_run(bool begin) {
	if (!ys::in_task()) return;
	Info &i = me();
	if (begin) i.dtors.push_back(shield_begin());
	else if (!i.dtors.empty()) {
		const bool was = i.dtors.back();
		i.dtors.pop_back();
		if (!was) shield_end();
	}
}
TaskH current_task_handle() {
	ys::SchedLock lk_;
	Info &m = me();
	auto *s = new TaskSt<Unit>();
	s->id = m.id;
	s->name = m.name;
	s->cur_only = true;
	s->cur_wl = m.endwl;
	return TaskH(s);
}
long next_task_id() { return g_next_id.fetch_add(1, std::memory_order_relaxed) + 1; }
std::string &current_name() { return me().name; }
void set_id(long id, const std::string &name) { ys::SchedLock lk_; me().id = id; me().name = name; }

Info *find_info(long id) { // the scheduler lock is held
	for (Info *i : infos())
		if (i->id == id) return i;
	return nullptr;
}
// a wait for one of `first` by the running task would close a cycle: the VM's message, else ""
std::string cycle_message(const std::vector<Info *> &first, bool is_lock, int line) {
	Info &m = *&me();
	std::vector<Info *> path;
	std::set<Info *> seen;
	std::function<bool(Info *)> dfs = [&](Info *t) {
		if (!seen.insert(t).second) return false;
		path.push_back(t);
		if (t == &m) return true;
		if (t->blocked) {
			std::vector<Info *> tg;
			targets(t, tg);
			for (Info *y : tg) if (dfs(y)) return true;
		}
		path.pop_back();
		return false;
	};
	bool found = false;
	for (Info *t : first) if (dfs(t)) { found = true; break; }
	if (!found) return "";
	Info *target = path[0];
	std::string msg = "task '" + m.name + "' (line " + std::to_string(ys::shown_line(line)) + ") " + (is_lock ? "waits for a lock held by task '" : "waits to join task '") + target->name + "'";
	if (target->blocked) msg += " (line " + std::to_string(ys::shown_line(target->line.load())) + ")";
	for (size_t i = 1; i < path.size(); i++)
		msg += std::string(", which ") + (path[i - 1]->wait_is_lock ? "waits for a lock held by task '" : "waits to join task '") + path[i]->name + "'";
	return msg;
}
void TaskBase::settle(int line, int col) {
	ys::SchedLock lk_;
	if (joined) return;
	if (cur_only) { // the task is not ours to join: wait until its Info goes away, with the same deadlock search
		Info &m = me();
		if (m.id == id) ys::raise("DeadlockError", "task '" + m.name + "' (line " + std::to_string(ys::shown_line(line)) + ") waits to join itself", line, col);
		Info *t = find_info(id);
		if (!t) return;
		std::string cyc = cycle_message({t}, false, line);
		if (!cyc.empty()) ys::raise("DeadlockError", cyc, line, col);
		m.wait_on = t;
		m.wait_id = id;
		m.wait_is_lock = false;
		struct Clear { Info &m; ~Clear() { m.wait_on = nullptr; m.wait_id = 0; } } clear{m};
		auto wl = cur_wl;
		while (find_info(id)) block(*wl, "Task.join", line, col);
		return;
	}
	if (!h.done()) {
		Info &m = me();
		if (m.id == id) ys::raise("DeadlockError", "task '" + m.name + "' (line " + std::to_string(ys::shown_line(line)) + ") waits to join itself", line, col);
		Info *t = find_info(id);
		if (t) {
			std::string cyc = cycle_message({t}, false, line);
			if (!cyc.empty()) ys::raise("DeadlockError", cyc, line, col);
		}
		if (!t && ys::g_prio_used && m.tp && h.task_ptr() && ys::task_prio(h.task_ptr()) < ys::task_prio(m.tp)) // the task has not started: it has no Info yet, its level is lifted directly
			ys::set_task_prio(h.task_ptr(), ys::task_prio(m.tp));
		m.wait_on = t;
		m.wait_id = id;
		m.wait_is_lock = false;
		const bool own = m.shielded && by == m.id && !late; // a cancelled task cleans up: the tasks that it had started are cancelled with it, it does not wait for them to finish their work
		struct Clear { Info &m; bool own; ~Clear() { m.wait_on = nullptr; m.wait_id = 0; if (own) ys::pass_cancel(nullptr); } } clear{m, own};
		if (own) {
			if (ys::cancel_pending()) h.cancel();
			else ys::pass_cancel(&h);
		}
		while (!h.done()) block(h.waiters(), "Task.join", line, col);
	}
	if (joined) return; // another joiner of this task ran first and recorded the outcome: it is written once, readers see it through the scheduler lock
	joined = true;
	try {
		h.result();
	} catch (const ys::Error &e) {
		if (e.is("CancelledError")) was_cancelled = true;
		else err = std::current_exception();
	} catch (const ys::Cancelled &) {
		was_cancelled = true;
	} catch (...) {
		err = std::current_exception();
	}
}
// the failure of a task whose last handle died: recorded in its scope when that scope still lives (the scope raises all of them at its end), else raised here
static void deliver(TaskBase *t) {
	t->failure_seen = true;
	if (t->scope && std::uncaught_exceptions() == t->scope->unc) { t->scope->errs.emplace_back(t->id, t->err); return; }
	std::rethrow_exception(t->err);
}
void ScopeMark::raise_pending() {
	auto v = std::move(errs);
	errs.clear();
	std::sort(v.begin(), v.end(), [](auto &a, auto &b) { return a.first < b.first; }); // spawn order
	if (v.size() == 1) std::rethrow_exception(v[0].second);
	std::vector<ys::Error> all;
	for (auto &x : v) {
		try { std::rethrow_exception(x.second); } catch (const ys::Error &e) { all.push_back(e); } catch (...) { std::rethrow_exception(x.second); }
	}
	ys::raise_aggregate(all);
}
// the handler of a block that holds task handles (its handles are gone, the failures of their tasks are in `errs`): the error that unwinds the scope goes first, the task failures follow in spawn order, as one
// AggregateError (the VM's mergeUnwound); with no task failure the error passes unchanged
void ScopeMark::unwind() {
	std::exception_ptr own = std::current_exception();
	auto v = std::move(errs);
	errs.clear();
	if (!v.empty()) {
		std::sort(v.begin(), v.end(), [](auto &a, auto &b) { return a.first < b.first; });
		try { std::rethrow_exception(own); }
		catch (const ys::Error &e) {
			std::vector<ys::Error> all{e};
			for (auto &x : v) {
				try { std::rethrow_exception(x.second); } catch (const ys::Error &te) { all.push_back(te); } catch (...) {}
			}
			if (all.size() > 1) ys::raise_aggregate(all);
		}
		catch (...) {}
	}
	std::rethrow_exception(own);
}
void TaskBase::scope_end() {
	ys::SchedLock lk_;
	if (!h.valid() || joined) {
		if (err && !failure_seen) deliver(this);
		return;
	}
	const bool unwinding = std::uncaught_exceptions() > (scope ? scope->unc : 0); // an error left the scope (more than the ones that were already on their way when the scope began: it may be in a __destruct__)
	if (unwinding || (scope && scope->early)) h.cancel(); // or `return` / `break` / `continue` did: cancel, then join
	try {
		settle(0, 0);
	} catch (...) {
		if (!joined && ys::cancel_pending()) { // this task was cancelled, and with it the tasks of its scopes; a scope always waits for them (each of them has its own grace time)
			h.cancel();
			struct Stay {
				const ys::ShieldState old = ys::set_shield({true});
				~Stay() { ys::set_shield(old); }
			} stay;
			try { settle(0, 0); } catch (...) { if (!unwinding) throw; }
		} else if (!unwinding) throw;
	}
	if (!err || failure_seen) return;
	if (!unwinding) deliver(this);
	else if (scope) { failure_seen = true; scope->errs.emplace_back(id, err); } // its own failure (not its cancellation) joins the scope's error (ScopeMark::unwind)
}
void error_from(const std::exception_ptr &e, int, int) {
	if (!ys::g_mt) std::rethrow_exception(e);
	// several workers: two joiners of one failed task must not copy the same error payload (a non-atomic count): each gets a copy made under the scheduler lock
	try {
		std::rethrow_exception(e);
	} catch (const ys::Error &er) {
		ys::SchedLock lk_;
		ys::Error mine = ys::clone_error(er);
		throw mine;
	}
}

void report_detached(const std::string &name, const std::string &what) {
	fflush(stdout);
	fprintf(stderr, "error in detached %s: %s\n", name.c_str(), what.c_str());
}

static int thread_ident(std::string &name) {
	Info &i = me();
	name = i.thr_id ? i.thr_name : "main";
	return i.thr_id;
}
ys::Handle spawn_core(std::function<void()> fn, TaskBase *owner, int prio, bool thread) {
	long id = owner->id;
	std::string name = owner->name;
	const Info &m = me();
	owner->by = m.id;
	owner->late = ys::cancel_pending();
	int tid = thread ? (int)id : m.thr_id; // a thread's tasks (children included, wherever they run) carry its identity
	std::string tname = thread ? name : m.thr_name;
	auto body = [fn = std::move(fn), id, name, tid, tname]() {
		set_id(id, name);
		me().thr_id = tid;
		me().thr_name = tname;
		if (ys::cancel_pending()) raise_cancelled(); // cancelled before it started: the function never runs
		struct DlGone { long id; ~DlGone() { ys::SchedLock lk_; g_dl_secs.erase(id); } } dl_gone{id}; // N10: the cancel_after text entry of a finished task (one per task forever before)
		fn();
	};
	return thread ? ys::spawn_thread(std::move(body), prio) : ys::spawn(std::move(body), prio);
}

int Select::wait(int line, int col) {
	wait_point();
	const int n = (int)cases_.size();
	// Every channel of the select is locked (in address order) while the cases are looked at and the chosen one fires; a wait gives all of them back. The select's own wait list is a
	// scheduler-lock list: a channel's notify() wakes it from under that channel's lock only.
	std::vector<ys::ObjLock *> lk;
	lk.reserve(cases_.size());
	for (auto &c : cases_) lk.push_back(&c.ch->mu);
	std::sort(lk.begin(), lk.end());
	lk.erase(std::unique(lk.begin(), lk.end()), lk.end());
	struct All {
		std::vector<ys::ObjLock *> &v;
		bool held = false;
		explicit All(std::vector<ys::ObjLock *> &x) : v(x) { take(); }
		void take() { for (auto *l : v) l->lock(); held = true; }
		void give() { for (size_t i = v.size(); i-- > 0;) v[i]->unlock(); held = false; }
		~All() { if (held) give(); }
	} all(lk);
	const ys::ObjLocks ls{lk.data(), lk.size()};
	auto ready = [&] {
		std::vector<int> r;
		for (int i = 0; i < n; i++)
			if (cases_[i].is_send ? cases_[i].ch->send_ready() : cases_[i].ch->recv_ready()) r.push_back(i);
		return r;
	};
	// N10: a send case copies its value (`__copy__` runs) after the locks are given back, as the VM copies with nothing locked; a case that is no longer ready afterwards waits again
	// (the copy is kept for it: a hook runs at most once per case and select, only for a case that was chosen)
	auto go = [&](std::vector<int> r) -> int {
		for (;;) {
			int pick = r[r.size() > 1 ? rnd() % r.size() : 0];
			SelCase &c = cases_[pick];
			if (c.prep && !c.prepped) {
				all.give();
				try { c.prep(); } catch (...) { all.take(); throw; }
				c.prepped = true;
				all.take();
				r = ready();
				if (r.empty()) return -1;
				continue;
			}
			if (c.fire(line, col)) return pick;
			r = ready();
			if (r.empty()) return -1;
		}
	};
	auto r = ready();
	if (!r.empty()) { int p = go(r); if (p >= 0) return p; }
	if (has_else_) return n;
	SelWait sw;
	struct Reg {
		std::vector<SelCase> &c;
		SelWait *w;
		Reg(std::vector<SelCase> &cs, SelWait *sel) : c(cs), w(sel) { for (size_t i = 0; i < c.size(); i++) c[i].ch->selw.push_back({w, (int)i, c[i].is_send, c[i].slot}); }
		~Reg() { for (auto &x : c) { auto &v = x.ch->selw; v.erase(std::remove_if(v.begin(), v.end(), [this](const SelReg &r) { return r.w == w; }), v.end()); } }
	} reg(cases_, &sw);
	int64_t dl = has_after_ ? deadline_ns(std::max(0.0, after_)) : 0;
	for (;;) {
		bool to = false;
		double left = has_after_ ? (double)(dl - ys::now_ns()) / 1e9 : 0;
		if (has_after_ && left <= 0) to = true;
		else {
			for (auto &c : cases_) if (!c.is_send) c.ch->notify_senders(&sw); // a select that waits to send there can now hand its value to this one
			sw.chosen.store(-1, std::memory_order_release);
			try {
				if (has_after_) to = block_until(sw.wl, ls, left, "select", line, col);
				else block(sw.wl, ls, "select", line, col);
			} catch (...) {
				const int ch = sw.chosen.exchange(-2);
				if (ch >= 0) return ch; // the value is here already: the cancel takes effect at the next wait
				throw;
			}
			const int ch = sw.chosen.exchange(-2);
			if (ch >= 0) return ch;
		}
		if (to) {
			auto r2 = ready();
			if (r2.empty()) return n;
			int p = go(r2);
			return p >= 0 ? p : n;
		}
		r = ready();
		if (!r.empty()) { int p = go(r); if (p >= 0) return p; }
	}
}

void MutexBase::lock(int line, int col) {
	if (!ys::g_prio_used.load(std::memory_order_relaxed)) {
		if (!ys::g_mt) { // one worker: tasks switch only at waits, plain stores are enough
			if (!locked.load(std::memory_order_relaxed)) { locked.store(true, std::memory_order_relaxed); owner.store(&me(), std::memory_order_relaxed); return; }
		} else {         // several workers: one compare-and-swap, then a short spin without any lock (the holder is usually on another core and lets go within nanoseconds)
			bool e = false;
			if (locked.compare_exchange_strong(e, true, std::memory_order_acquire)) { owner.store(&me(), std::memory_order_relaxed); return; }
			for (int i = 0; i < 400; i++) {
				ys::cpu_relax();
				if (locked.load(std::memory_order_relaxed)) continue;
				e = false;
				if (locked.compare_exchange_strong(e, true, std::memory_order_acquire)) { owner.store(&me(), std::memory_order_relaxed); return; }
			}
		}
	}
	lock_slow(line, col);
}
void MutexBase::lock_slow(int line, int col) {
	ys::SchedLock lk_;
	Info &i = me();
	struct Wait { // counted while this task may park: unlock() takes the scheduler lock to wake it only when someone is counted
		std::atomic<int> &w;
		explicit Wait(std::atomic<int> &x) : w(x) { w.fetch_add(1, std::memory_order_seq_cst); }
		~Wait() { w.fetch_sub(1, std::memory_order_relaxed); }
	} wait_(waiters);
	int spins = 0;
	while (locked.load(std::memory_order_relaxed) || locked.exchange(true, std::memory_order_acquire)) {
		if (spins < 4) { spins++; ys::spin_wait(300, [this] { return !locked.load(std::memory_order_relaxed); }); continue; } // held for a few instructions: wait here instead of parking (the lock was dropped meanwhile: look again)
		Info *h = static_cast<Info *>(owner.load(std::memory_order_relaxed));
		if (!h) { ys::cpu_relax(); continue; } // a holder that has locked but not yet written its name
		if (h == &i) ys::raise("DeadlockError", "task '" + i.name + "' (line " + std::to_string(ys::shown_line(line)) + ") locks a Mutex it already holds", line, col);
		std::string cyc = cycle_message({h}, true, line);
		if (!cyc.empty()) ys::raise("DeadlockError", cyc, line, col);
		i.wait_on = h;
		i.wait_is_lock = true;
		i.wait_mx = this;
		struct Clear { Info &i; ~Clear() { i.wait_on = nullptr; i.wait_mx = nullptr; } } clear{i};
		block(q, "Mutex.lock", line, col);
	}
	owner.store(&i, std::memory_order_relaxed);
}
void MutexBase::unlock() {
	if (!ys::g_prio_used.load(std::memory_order_relaxed)) {
		if (!ys::g_mt) { // one worker
			owner.store(nullptr, std::memory_order_relaxed);
			locked.store(false, std::memory_order_relaxed);
			if (q.head) ys::wake_one(q);
			return;
		}
		// several workers: release, then look for a parked waiter (seq_cst on both sides: a waiter that saw the lock held has counted itself before it looked)
		owner.store(nullptr, std::memory_order_relaxed);
		locked.exchange(false, std::memory_order_seq_cst);
		if (waiters.load(std::memory_order_seq_cst) == 0) return;
		ys::SchedLock lk_;
		ys::wake_one(q);
		return;
	}
	ys::SchedLock lk_;
	owner.store(nullptr, std::memory_order_relaxed);
	locked.store(false, std::memory_order_seq_cst);
	ys::wake_one(q);
	if (ys::g_prio_used) { // the releasing task loses what the waiters gave it
		Info &m = me();
		if (m.tp && ys::task_prio(m.tp) > ys::task_base_prio(m.tp)) prio_recompute(&m);
	}
}

// ---- RwLock -----------------------------------------------------------------------------------------------------------------
// grant the lock to the waiters at the front of the queue that can enter now: one writer, or every reader up to the next writer
void RwBase::pump() {
	while (!waitq.empty()) {
		Waiter *w = waitq.front();
		if (w->write) {
			if (writer || !readers.empty()) break;
			writer = w->who;
		} else {
			if (writer) break;
			readers.push_back(w->who);
		}
		waitq.pop_front();
		w->granted = true;
		ys::wake_one(w->wl);
		if (w->write) break;
	}
}
void RwBase::release(bool write) {
	ys::SchedLock lk_;
	void *who = &me();
	if (write) writer = nullptr;
	else {
		auto it = std::find(readers.begin(), readers.end(), who);
		if (it != readers.end()) readers.erase(it);
	}
	pump();
	if (ys::g_prio_used) {
		Info &m = me();
		if (m.tp && ys::task_prio(m.tp) > ys::task_base_prio(m.tp)) prio_recompute(&m);
		std::vector<void *> now;
		if (writer) now.push_back(writer); else now = readers;
		for (void *h : now) if (infos().count(static_cast<Info *>(h))) prio_recompute(static_cast<Info *>(h));
	}
}
void RwBase::acquire(bool write, int line, int col) {
	ys::SchedLock lk_;
	Info &i = me();
	const bool holds_read = std::find(readers.begin(), readers.end(), (void *)&i) != readers.end();
	if (writer == &i)
		ys::raise("DeadlockError", "task '" + i.name + "' (line " + std::to_string(ys::shown_line(line)) + ") " + (write ? "writes" : "reads") + " a RwLock it already holds for writing", line, col);
	if (write && holds_read)
		ys::raise("DeadlockError", "task '" + i.name + "' (line " + std::to_string(ys::shown_line(line)) + ") asks for write() of a RwLock it holds a read guard of: there is no upgrade (use write() from the start)", line, col);
	const bool free = write ? (!writer && readers.empty() && waitq.empty()) : (!writer && waitq.empty());
	if (free) {
		if (write) writer = &i; else readers.push_back(&i);
		return;
	}
	std::vector<Info *> holders;
	if (writer) holders.push_back(static_cast<Info *>(writer));
	else for (void *r : readers) holders.push_back(static_cast<Info *>(r));
	std::string cyc = cycle_message(holders, true, line);
	if (!cyc.empty()) ys::raise("DeadlockError", cyc, line, col);
	Waiter w{&i, write, {}, false};
	waitq.push_back(&w);
	i.wait_rw = this;
	i.wait_is_lock = true;
	i.wait_on = holders.empty() ? nullptr : holders[0];
	struct Done { // however the wait ends, a cancelled or failed waiter leaves the queue (and gives back a grant it did not use)
		RwBase *r; Waiter &w; Info &i; bool write;
		~Done() {
			i.wait_rw = nullptr;
			i.wait_on = nullptr;
			if (w.granted) return;
			auto it = std::find(r->waitq.begin(), r->waitq.end(), &w);
			if (it != r->waitq.end()) { r->waitq.erase(it); r->pump(); } // a reader behind a cancelled writer may enter now
		}
	} done{this, w, i, write};
	try {
		while (!w.granted) block(w.wl, write ? "RwLock.write" : "RwLock.read", line, col);
	} catch (...) {
		if (w.granted) { w.granted = false; release(write); } // granted and woken for another reason in the same turn: give it back
		throw;
	}
}

// the library hook for a native task (src/conc.cpp, g_concNative): a library called through the VM bridge (Socket, FileStream) parks the task instead of blocking the worker
static bool native_can_yield() { return !g_det && ys::in_task(); }
static int native_wait_fd(int fd, bool forWrite, double timeout, int line, int) {
#ifdef _WIN32 // a socket: the files of the core are not waited for here (concWaitFd)
	if (fd < 0) return -1; // WSAPoll reports an invalid socket as ready at once: the library waits by itself
	WSAPOLLFD p{(SOCKET)fd, (short)(forWrite ? POLLOUT : POLLIN), 0};
	if (WSAPoll(&p, 1, 0) != 0) return 1;
#else
	pollfd p{fd, (short)(forWrite ? POLLOUT : POLLIN), 0};
	if (poll(&p, 1, 0) != 0) return 1;
#endif // (above: ready now, or in error: the real call reports it)
	if (timeout == 0) return 0;
	ys::bridge::Release rel; // the task parks: the VM bridge lock goes back for the whole wait (the other tasks, on every worker, keep calling libraries)
	try {
		return ys::wait_fd_for(fd, forWrite ? 4u : 1u, timeout < 0 ? -1 : (int64_t)(std::min(timeout, 4e9) * 1e9)) ? 1 : 0; // the numbers are the epoll ones: 1 in, 4 out
	} catch (const ys::Cancelled &) {
		wait_cut(forWrite ? "a write" : "a read", line);
	}
	return 0;
}

// N11 (D210): a library's task with a C++ body (concSpawn): a detached native task, on any worker, without the bridge lock
static void native_spawn(std::function<void()> body) {
	ys::want_pool();
	spawn_detached(std::move(body));
}

int run_main(const char *script, void (*body)(), const char *flags) {
	static void (*g_body)() = nullptr;
	static std::string g_flags;
	g_body = body;
	g_flags = flags ? flags : "";
	if (const char *e = std::getenv("YS_TASK_FLAGS")) g_flags += std::string(" ") + e;
	return ys::run_main(script, [] {
		std::istringstream in(g_flags);
		std::string tok;
		int workers = -1; // -1: hardware threads
		bool mt_ok = true, ffi = false, threads = false, usesBridge = false;
		while (in >> tok) {
			size_t eq = tok.find('=');
			std::string k = tok.substr(0, eq), v = eq == std::string::npos ? "" : tok.substr(eq + 1);
			if (k == "task-stack") ys::set_task_stack((size_t)std::atoll(v.c_str()));
			else if (k == "task-budget") ys::set_budget(std::atoi(v.c_str()));
			else if (k == "cleanup-grace") g_grace = std::atof(v.c_str());
			else if (k == "workers") workers = std::atoi(v.c_str());
			else if (k == "mt-bridge") usesBridge = true; // it reaches the VM bridge (library objects, built-in functions): fine on several workers where the bridge lock exists
			else if (k == "mt-unsafe") mt_ok = false; // the emitter: this program's code reaches runtime parts that are not audited for several workers
			else if (k == "dtors") {} // N7 flag, ignored since N10 (a task's result is no longer kept to the end of the program)
			else if (k == "ffi") ffi = true;          // it calls C: its tasks share one worker (a C library is not known to be thread safe), its Thread.start threads are real
			else if (k == "threads") threads = true;  // it has Thread.start
			else if (k == "deterministic") { g_det = true; uint64_t sd = (uint64_t)std::atoll(v.c_str()); ys::set_deterministic(sd); g_rng = (sd + 1) * 0x9E3779B97F4A7C15ull; }
		}
		if (const char *e = std::getenv("YMM_WORKERS"); e && !g_det) workers = std::atoi(e); // over the number built in with --workers=N
		if (usesBridge) ys::bridge::gc_off(); // D210: a Value held in native code (a library object, a Server) is not a root of the VM's collector, which would run its destructor while it is in use
		if (ffi && mt_ok && workers != 1) { if (workers > 1 && std::getenv("YS_WORKERS_NOTE")) fprintf(stderr, "ys: this program calls C libraries: its tasks run on one worker (its Thread.start threads are OS threads)\n"); workers = 1; }
		ys::set_threads(threads && mt_ok && !g_det);
		ys::set_pin_children(ffi); // a program that calls C keeps the children of a thread on it (its handles are pinned there; its pool is one worker anyway)
		if (!mt_ok && workers != 1) { if (workers > 1 && std::getenv("YS_WORKERS_NOTE")) fprintf(stderr, "ys: this program uses runtime parts that are not thread safe: running on one worker\n"); workers = 1; }
#ifdef YLANG_BRIDGE_MT
		if (mt_ok && !g_det && (workers != 1 || threads)) ys::bridge::enable(); // several threads will run: VM objects are per thread, the bridge takes its lock
#else
		if (usesBridge && mt_ok && workers != 1) workers = 1; // MSVC: the VM state is one global, a program that uses the bridge keeps one worker
#endif
		ys::set_workers(workers < 0 ? 0 : workers);
		ys::set_thread_init_hook([] { ys::frames_left = (int)ys::max_depth - 1; });
		ys::set_context_hooks(&kHooks);
		ys::dtor_hook = destructor_run;
		g_concDestructor = destructor_run;
		g_concNative = ConcNativeHooks{native_can_yield, native_wait_fd, native_spawn, [] { if (ys::bridge::g_on) ys::bridge::lock_slow(); }, [] { if (ys::bridge::g_on) ys::bridge::unlock_slow(); }, [] { if (!g_det && ys::in_task() && ys::g_budget > 0) ys::g_budget = 0; }, ys::call_done, [](const std::function<void()> &fn) { ys::bridge::Release rel; fn(); }};
		ys::ffi_rt::thread_ident = thread_ident;
		ys::set_quiesce_hook(on_quiesce);
		const size_t sz = (size_t)1 << 30;
#ifdef YS_CTX_FIBER
		void *const stk = nullptr; // Windows: the root's fiber reserves the big stack itself
		const bool have_stk = true;
#else
		void *stk = mmap(nullptr, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
		const bool have_stk = stk != MAP_FAILED;
#endif
		try {
			if (!have_stk) ys::run(g_body);
			else ys::run(g_body, static_cast<char *>(stk), sz);
			if (workers != 1) ys::sweep_ended_workers(); // the workers are joined: what they left behind gets its destructors
		} catch (const ys::DeadlockError &e) {
			ys::raise("DeadlockError", e.what(), 0, 0);
		}
	});
}

} // namespace tk
} // namespace ys
#endif
