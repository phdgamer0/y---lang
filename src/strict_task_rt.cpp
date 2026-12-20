// Native tasks of `#mode=strict` programs: the part of include/ylang/strict_task.hpp that is not a template. Linux x86-64 only (elsewhere empty).
#if defined(__x86_64__) && defined(__linux__)
#include "ylang/strict_task.hpp"
#include <sys/mman.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <sstream>

namespace ys {
namespace tk {
namespace {

struct Info { // what the DeadlockError text and CancelledError need to know about the running task
	long id = 0;
	std::string name = "main";
	const char *what = nullptr;
	int line = 0;
	bool blocked = false;
	bool shielded = false;
	int64_t shield_deadline = 0;
	std::string deadlock_msg;
	ys::Task *tp = nullptr;
	Info *wait_on = nullptr; // the task (join) or the holder (lock) this one waits for
	bool wait_is_lock = false;
	Info();
	~Info();
};
std::set<Info *> &infos() { static std::set<Info *> s; return s; }
Info::Info() { tp = ys::current_task_ptr(); infos().insert(this); }
Info::~Info() { infos().erase(this); }
ys::TaskLocal<Info> g_info;
Info &me() { return g_info.get(); }

}
ScopeMark *g_scope_top = nullptr;
namespace {
long g_next_id = 0;
double g_grace = 5.0;
uint64_t g_rng = 0x9E3779B97F4A7C15ull;
bool g_det = false;

std::string num(double d) {
	char b[64];
	snprintf(b, sizeof b, "%g", d);
	return b;
}

// ---- per-task copies of strict_rt's globals ---------------------------------------------------------------------------
struct Saved {
	long depth = 1, soft = 0;
	char *floor = nullptr;
	std::vector<const std::vector<const char *> *> tries;
	ScopeMark *scope = nullptr;
};
Saved g_sched;
bool g_first = true;
long g_default_soft = 0;
void load(Saved &s) {
	ys::depth = s.depth;
	ys::soft_depth = s.soft;
	ys::stack_floor = s.floor;
	ys::try_regs.swap(s.tries);
	g_scope_top = s.scope;
}
void store(Saved &s) {
	s.depth = ys::depth;
	s.soft = ys::soft_depth;
	s.floor = ys::stack_floor;
	ys::try_regs.swap(s.tries);
	s.scope = g_scope_top;
}
void hook_enter(void *&st) {
	store(g_sched); // the scheduler's own values wait while the task runs (store/load swap try_regs)
	if (!st) {
		auto *n = new Saved();
		if (g_first) { g_first = false; n->soft = g_default_soft; n->floor = ys::g_stack_limit; }
		else { n->soft = 0; n->floor = ys::g_stack_limit; } // a task: every call checks the stack address (64 KB)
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
	for (Info *i : v) r += (r.empty() ? "" : "; ") + i->name + " (line " + std::to_string(i->line) + ") in " + i->what;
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
bool wait_core(ys::WaitList &wl, bool timed, double secs, const char *what, int line, int col) {
	Info &i = me();
	i.what = what;
	i.line = line;
	i.blocked = true;
	bool to = false;
	try {
		if (i.shielded) { // a handler of a CancelledError may block, but only up to --cleanup-grace seconds
			int64_t now = ys::now_ns();
			int64_t dl = i.shield_deadline;
			if (timed) dl = std::min<int64_t>(dl, now + (int64_t)(secs * 1e9));
			if (dl <= now) {
				i.blocked = false;
				if (timed && now + (int64_t)(secs * 1e9) <= i.shield_deadline) return true;
				i.shielded = false;
				ys::set_shield(false);
				ys::raise("CancelledError", "cleanup did not finish within " + num(g_grace) + " s: " + i.name + " is blocked in " + what, line, 0);
			}
			to = ys::block_on_until(wl, dl);
			if (to && !(timed && now + (int64_t)(secs * 1e9) <= i.shield_deadline)) {
				i.blocked = false;
				i.shielded = false;
				ys::set_shield(false);
				ys::raise("CancelledError", "cleanup did not finish within " + num(g_grace) + " s: " + i.name + " is blocked in " + what, line, 0);
			}
		} else if (timed) to = ys::block_on_until(wl, ys::now_ns() + (int64_t)(secs * 1e9));
		else ys::block_on(wl);
	} catch (const ys::Cancelled &) {
		i.blocked = false;
		raise_cancelled();
	}
	after_wake(i, line, col);
	return to;
}

} // namespace

void raise_cancelled() { ys::raise("CancelledError", "task '" + me().name + "' was cancelled", 0, 0); }
void raise_timeout(const char *what, double seconds, int line, int col) { ys::raise("TimeoutError", std::string(what) + " timed out after " + num(seconds) + " seconds", line, col); }
long current_id() { return me().id; }
void raise_closed(bool empty, int line, int col) { ys::raise("ClosedError", empty ? "channel is closed and empty" : "channel is closed", line, col); }
void block(ys::WaitList &wl, const char *what, int line, int col) { wait_core(wl, false, 0, what, line, col); }
bool block_until(ys::WaitList &wl, double seconds, const char *what, int line, int col) { return wait_core(wl, true, seconds, what, line, col); }
void sleep_s(double seconds, int line, int col) {
	sync();
	if (!(seconds > 0)) { yield_(line, col); return; }
	ys::WaitList w;
	wait_core(w, true, seconds, "sleep", line, col);
}
void yield_(int line, int col) {
	try { ys::yield(); } catch (const ys::Cancelled &) { raise_cancelled(); }
	(void)line; (void)col;
}
void tick_slow() {
	try { ys::tick_slow(); } catch (const ys::Cancelled &) { raise_cancelled(); }
}
void sync() { ys::sync_point(); }
uint64_t rnd() {
	g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17;
	return g_rng;
}
void shield_begin() {
	Info &i = me();
	if (!ys::cancel_pending()) return;
	i.shielded = true;
	i.shield_deadline = ys::now_ns() + (int64_t)(g_grace * 1e9);
	ys::set_shield(true);
}
void shield_end() {
	Info &i = me();
	if (!i.shielded) return;
	i.shielded = false;
	ys::set_shield(false);
}
long next_task_id() { return ++g_next_id; }
std::string &current_name() { return me().name; }
void set_id(long id, const std::string &name) { me().id = id; me().name = name; }

Info *find_info(long id) {
	for (Info *i : infos())
		if (i->id == id) return i;
	return nullptr;
}
// a wait for `target` by the running task would close a cycle: the VM's message, else ""
std::string cycle_message(Info *target, bool is_lock, int line, const std::string &target_name) {
	Info &m = me();
	std::vector<Info *> chain;
	for (Info *t = target; t; t = t->blocked ? t->wait_on : nullptr) {
		chain.push_back(t);
		if (t == &m) break;
		if (chain.size() > 100000) return "";
	}
	if (chain.empty() || chain.back() != &m) return "";
	std::string msg = "task '" + m.name + "' (line " + std::to_string(line) + ") " + (is_lock ? "waits for a lock held by task '" : "waits to join task '") + target_name + "'";
	if (target->blocked) msg += " (line " + std::to_string(target->line) + ")";
	for (size_t i = 1; i < chain.size(); i++)
		msg += std::string(", which ") + (chain[i - 1]->wait_is_lock ? "waits for a lock held by task '" : "waits to join task '") + chain[i - 1]->wait_on->name + "'";
	return msg;
}
void TaskBase::settle(int line, int col) {
	if (joined) return;
	if (!h.done()) {
		Info &m = me();
		if (m.id == id) ys::raise("DeadlockError", "task '" + m.name + "' (line " + std::to_string(line) + ") waits to join itself", line, col);
		Info *t = find_info(id);
		if (t) {
			std::string cyc = cycle_message(t, false, line, name);
			if (!cyc.empty()) ys::raise("DeadlockError", cyc, line, col);
		}
		m.wait_on = t;
		m.wait_is_lock = false;
		struct Clear { Info &m; ~Clear() { m.wait_on = nullptr; } } clear{m};
		while (!h.done()) block(h.waiters(), "Task.join", line, col);
	}
	joined = true;
	try {
		h.join();
	} catch (const ys::Error &e) {
		if (e.is("CancelledError")) was_cancelled = true;
		else err = std::current_exception();
	} catch (const ys::Cancelled &) {
		was_cancelled = true;
	} catch (...) {
		err = std::current_exception();
	}
}
void TaskBase::scope_end() {
	if (!h.valid() || joined) {
		if (err && !failure_seen) { failure_seen = true; std::rethrow_exception(err); }
		return;
	}
	if (std::uncaught_exceptions() > 0) { // the scope is unwinding on an error: cancel the task, wait for it, drop its outcome
		h.cancel();
		try { settle(0, 0); } catch (...) {}
		return;
	}
	if (scope && scope->early) h.cancel(); // `return` / `break` / `continue` left the scope: cancel, then join
	settle(0, 0);
	if (err && !failure_seen) {
		failure_seen = true;
		std::rethrow_exception(err);
	}
}
void error_from(const std::exception_ptr &e, int, int) { std::rethrow_exception(e); }

ys::Handle spawn_core(std::function<void()> fn, TaskBase *owner) {
	long id = owner->id;
	std::string name = owner->name;
	return ys::spawn([fn = std::move(fn), id, name]() {
		set_id(id, name);
		fn();
	});
}

int Select::wait(int line, int col) {
	sync();
	const int n = (int)cases_.size();
	auto ready = [&] {
		std::vector<int> r;
		for (int i = 0; i < n; i++)
			if (cases_[i].is_send ? cases_[i].ch->send_ready() : cases_[i].ch->recv_ready()) r.push_back(i);
		return r;
	};
	auto go = [&](const std::vector<int> &r) {
		int pick = r[r.size() > 1 ? rnd() % r.size() : 0];
		cases_[pick].fire();
		return pick;
	};
	auto r = ready();
	if (!r.empty()) return go(r);
	if (has_else_) return n;
	ys::WaitList sw;
	struct Reg {
		std::vector<SelCase> &c;
		ys::WaitList *w;
		Reg(std::vector<SelCase> &cs, ys::WaitList *wl) : c(cs), w(wl) { for (auto &x : c) x.ch->selw.push_back(w); }
		~Reg() { for (auto &x : c) { auto &v = x.ch->selw; v.erase(std::remove(v.begin(), v.end(), w), v.end()); } }
	} reg(cases_, &sw);
	int64_t dl = has_after_ ? ys::now_ns() + (int64_t)(after_ * 1e9) : 0;
	for (;;) {
		if (has_after_) {
			double left = (double)(dl - ys::now_ns()) / 1e9;
			if (left <= 0 || block_until(sw, left, "select", line, col)) {
				auto r2 = ready();
				return r2.empty() ? n : go(r2);
			}
		} else block(sw, "select", line, col);
		r = ready();
		if (!r.empty()) return go(r);
	}
}

void MutexBase::lock(int line, int col) {
	Info &i = me();
	while (locked) {
		if (owner == &i) ys::raise("DeadlockError", "task '" + i.name + "' (line " + std::to_string(line) + ") locks a Mutex it already holds", line, col);
		Info *h = static_cast<Info *>(owner);
		std::string cyc = cycle_message(h, true, line, h->name);
		if (!cyc.empty()) ys::raise("DeadlockError", cyc, line, col);
		i.wait_on = h;
		i.wait_is_lock = true;
		struct Clear { Info &i; ~Clear() { i.wait_on = nullptr; } } clear{i};
		block(q, "Mutex.lock", line, col);
	}
	locked = true;
	owner = &i;
}
void MutexBase::unlock() {
	locked = false;
	owner = nullptr;
	ys::wake_one(q);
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
		while (in >> tok) {
			size_t eq = tok.find('=');
			std::string k = tok.substr(0, eq), v = eq == std::string::npos ? "" : tok.substr(eq + 1);
			if (k == "task-stack") ys::set_task_stack((size_t)std::atoll(v.c_str()));
			else if (k == "task-budget") ys::set_budget(std::atoi(v.c_str()));
			else if (k == "cleanup-grace") g_grace = std::atof(v.c_str());
			else if (k == "deterministic") { g_det = true; uint64_t sd = (uint64_t)std::atoll(v.c_str()); ys::set_deterministic(sd); g_rng = (sd + 1) * 0x9E3779B97F4A7C15ull; }
		}
		g_default_soft = ys::soft_depth;
		ys::set_context_hooks(&kHooks);
		ys::set_quiesce_hook(on_quiesce);
		const size_t sz = (size_t)1 << 30;
		void *stk = mmap(nullptr, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
		try {
			if (stk == MAP_FAILED) ys::run(g_body);
			else ys::run(g_body, static_cast<char *>(stk), sz);
		} catch (const ys::DeadlockError &e) {
			ys::raise("DeadlockError", e.what(), 0, 0);
		}
	});
}

} // namespace tk
} // namespace ys
#endif
