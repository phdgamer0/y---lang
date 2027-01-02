// Concurrency in the VM: tasks on ONE worker thread (docs/concurrency.md, docs/concurrency-design.md, docs/concurrency-proposal.md).
//
// Model. A task is a coroutine: its own C stack (ucontext on POSIX, a fiber on Windows), its own VM (value stack and frames, a 64 KB
// slot by default) and its own TaskCtx (the recursion guards, the hot state g_hot is swapped in and out). There is NO second OS thread:
// a thread, even an idle one, would turn every shared_ptr count atomic (+15-42% on object-heavy programs, proposal 9.3). Timers wait in
// the worker itself. One heap and one cycle-collector list serve every task (no ownership domains at one worker); the collector marks from
// the roots of every task.
//
// A task runs until it blocks (join, recv, send, lock, sleep, yield, select), until its loop budget runs out (back-edge preemption in
// the VM, only while another task is ready), or until it ends. Ready tasks start and resume in FIFO order. Under --deterministic=SEED
// every sync operation is a scheduling point where a seeded generator may switch, the clock is virtual and choices (select) are seeded.
#if defined(__APPLE__) && !defined(_XOPEN_SOURCE)
#define _XOPEN_SOURCE 600
#define _DARWIN_C_SOURCE // keep MAP_ANONYMOUS and the other Darwin names that _XOPEN_SOURCE hides
#endif
#include "ylang/conc.hpp"
#include "ylang/fixed.hpp"
// AddressSanitizer must be told about the stack switch: without it every exception thrown on a task stack is reported as a stack-buffer-overflow
#if !defined(_WIN32)
#if defined(__SANITIZE_ADDRESS__)
#define YL_ASAN_FIBERS 1
#elif defined(__has_feature) // a separate #if: MSVC rejects __has_feature(...) even behind a false defined()
#if __has_feature(address_sanitizer)
#define YL_ASAN_FIBERS 1
#endif
#endif
#endif
#ifdef YL_ASAN_FIBERS
#include <sanitizer/common_interface_defs.h>
#endif
#include "ylang/lexer.hpp"
#include "ylang/parser.hpp"
#include "ylang/vm.hpp"
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <exception>
#include <map>
#include <random>
#include <thread>
#include <unordered_map>
#ifndef _WIN32
#include <poll.h>
#include <stdio.h>
#include <unistd.h>
#endif
#ifdef _WIN32
#include <windows.h>
using pollfd = WSAPOLLFD; // winsock2.h comes in with ylang/types.hpp (before windows.h)
using nfds_t = ULONG;
static int sysPoll(pollfd *f, nfds_t n, int ms) { return WSAPoll(f, n, ms); }
#else
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <ucontext.h>
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif
static int sysPoll(pollfd *f, nfds_t n, int ms) { return poll(f, n, ms); }
#endif
static pollfd ioPollfd(int fd, bool write) { // Windows: a socket (a library passes it as int); the files of the core are never waited for there (concWaitFd)
	pollfd p{};
	p.fd = (decltype(p.fd))fd;
	p.events = (short)(write ? POLLOUT : POLLIN);
	return p;
}

bool g_concActive = false;

namespace {
constexpr size_t kCStack = 1u << 20; // the C stack of a task: virtual until touched; native recursion inside a task (deep copies, nested runs) must fit
constexpr int kTaskRunDepth = 24;    // nested run() calls (natives calling back into the VM) a task may have: the limit of 500 minus this is its starting depth
constexpr int kTaskNestDepth = 500;  // starting NestGuard depth: a task may nest containers 500 deep (the main task 1000)

struct TaskRec;
struct MutexRec;
struct RwRec;
using TaskP = std::shared_ptr<TaskRec>;
enum class Wake { None, Woken, Timeout, Cancelled, Deadlock };

struct Coro {
#ifdef _WIN32
	void *fiber = nullptr;
#else
	ucontext_t uc;
	void *stack = nullptr;
#ifdef YL_ASAN_FIBERS
	void *asanFake = nullptr;              // the fake stack of this coroutine while it is switched out
	const void *asanBottom = nullptr;      // its stack bounds (a task: its mmap; main: learnt at the first switch away from it)
	size_t asanSize = 0;
#endif
#endif
	bool made = false;
	uintptr_t top = 0; // where the task's frames begin on its C stack (0: the main task, or not started)
};

struct SelRec;
struct Waiter { // one parked task's interest in one channel
	TaskRec *task = nullptr;
	int idx = 0;
	bool isSend = false;
	Value val;            // a send: the value
	bool needCopy = false; // a select send: copied only when its case is chosen
	bool dead = false;
	bool fired = false;
	bool closedWake = false;
	std::shared_ptr<SelRec> sel; // a case of a select (null: a plain send/recv)
	Value got;
};
using WaiterP = std::shared_ptr<Waiter>;

struct TaskRec {
	int id = 0;
	std::string name;
	int line = 0;
	enum State { Ready, Running, Blocked, Done } st = Ready;
	Coro co;
	std::unique_ptr<TaskCtx> ownCtx;
	TaskCtx *ctx = nullptr;
	struct { void *caught = nullptr; unsigned uncaught = 0; } eh; // the C++ exception bookkeeping of the thread, per task
	// entry
	Value fn;
	std::vector<Value> args;
	std::shared_ptr<Env> globals;
	std::function<Value(MethodCallExpr *)> methodResolver;
	std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> importResolver;
	std::string moduleDir;
	// outcome
	Value result;
	bool failed = false, cancelledEnd = false, taken = false;
	bool hasResult = false; // started in a strict file with a result type: join() raises when the task was cancelled (`__task_result`, markTaskResult in src/compiler.cpp)
	bool detached = false; // `spawn detached<<f()>>`: no handle, cancelled when main ends, a failure is printed to stderr
	std::unique_ptr<LangError> err;
	// cancellation
	bool cancelReq = false;
	double shieldSince = 0; // when TaskHot::shielded was set: the cleanup of a cancelled task may wait, but not for ever
	const char *graceOver = nullptr; // the wait that the end of the cleanup grace cut short (park): its CancelledError says so
	bool graceWait = false;  // the timer of the present wait is the end of the cleanup grace, not a timeout of the program
	bool scopeWait = false;  // the present wait is a scope that waits for its tasks: the grace time does not cut it
	bool cancelSeen = false; // the cancellation has been raised in the task at least once
	std::vector<std::weak_ptr<TaskRec>> children;
	// waiting
	std::string waitWhat;
	int waitLine = 0;
	TaskRec *waitOn = nullptr; // the task this one waits for (join): the edge of a wait cycle
	MutexRec *waitMtx = nullptr; // the Mutex / RwLock this one waits for: its holders are the edges (they change at every hand-off)
	RwRec *waitRw = nullptr;
	bool waitIsLock = false;
	int threadId = 0;         // the `Thread.start` thread this task belongs to: its own id for the thread's task, inherited by every task it spawns (0: none). FFI handles opened in a thread are pinned to it
	std::string threadName;   // "thread N" of that thread, for the error text
	int basePrio = 1, effPrio = 1; // 0 low, 1 normal, 2 high: the base level and the level after inheritance (docs/concurrency-1.1-design.md 4.3)
	// cancel_after: one deadline timer per task
	std::multimap<std::pair<double, uint64_t>, TaskRec *>::iterator dlIt;
	bool hasDl = false;
	bool deadlineHit = false; // the deadline fired: the task's cancellation is a DeadlineError
	double dlSecs = 0;
	Wake wake = Wake::None;
	std::string wakeMsg;
	std::multimap<std::pair<double, uint64_t>, TaskRec *>::iterator timerIt;
	bool hasTimer = false;
	bool ioWait = false; // parked in Sched::io (waiting for a file descriptor)
	std::vector<TaskRec *> joiners;
	std::vector<WaiterP> waiting;
	std::vector<Value> pinned;
	std::vector<std::pair<int, LangError>> scopeErrs; // failures found when a task handle died at a scope exit
	std::vector<std::pair<int, LangError>> unwoundErrs; // ... while an error unwound that scope: they join that error in an AggregateError (g_concMergeUnwound)
	struct Held { std::vector<std::pair<int, LangError>> scopeErrs, unwoundErrs; int uncaught; bool shielded; };
	std::vector<Held> held; // one per __destruct__ that runs: the state of the scope that dropped the object (destructorImpl)
	int uncaught = 0;       // std::uncaught_exceptions() when the innermost __destruct__ began: only more than that is an error that unwinds the running code
};

struct ChanRec {
	size_t cap = 0;
	std::deque<Value> buf;
	bool closed = false;
	std::deque<WaiterP> rq, sq;
	std::string elem;
	std::shared_ptr<TypeSpec> espec; // `Channel[T]`: what a send checks (and converts: an int sent on a Channel[float] becomes a float)
};
// `Channel[T]`: the element type as a TypeSpec (null for none and for `any`)
std::shared_ptr<TypeSpec> elemSpec(const std::string &text, int l, int c) {
	if (text.empty() || text == "any")
		return nullptr;
	try {
		auto toks = tokenize(text);
		Parser p(toks);
		return p.parseTypeSpec(false, false);
	} catch (...) {
		throw TypeError("Channel[" + text + "]: not a type", l, c);
	}
}
// the value to send: `in` itself (checked) or the converted `tmp`; an object is only checked, never copied here (a copy would run its
// __copy__ and make it look shared: a send moves a value nothing else holds)
const Value &fitElem(const ChanRec &ch, const Value &in, Value &tmp, int l, int c) {
	if (!ch.espec)
		return in;
	const std::string what = "a value sent on Channel[" + ch.elem + "]";
	if (in.type == ValueType::INSTANCE || in.type == ValueType::REFERENCE) {
		checkFitOnly(in, ch.espec, what, l, c);
		return in;
	}
	tmp = in;
	enforceType(tmp, ch.espec, what, l, c);
	return tmp;
}
struct MutexRec {
	Value value;
	bool locked = false;
	TaskRec *holder = nullptr;
	std::deque<TaskRec *> waitq;
};
// RwLock[T]: many readers or one writer; a reader that arrives while a writer waits queues behind it (writer preference); no upgrade
struct RwRec {
	Value value;
	Value constView; // what a read guard points at: `value` with the const flag, refreshed at every read grant
	TaskRec *writer = nullptr;
	std::vector<TaskRec *> readers; // one entry per read guard alive
	struct Waiter {
		TaskRec *t;
		bool write;
	};
	std::deque<Waiter> waitq;
};
struct AtomicRec {
	y_i128 v = 0;
	uint8_t kind = 0; // FW_* of a fixed-width atomic, 0: a plain int (64-bit)
	bool isBool = false;
};
struct SelCase {
	bool isSend = false;
	std::shared_ptr<ChanRec> ch;
	Value chVal; // keeps the channel alive and visible to the collector
	Value val;
};
struct SelRec {
	std::vector<SelCase> cases;
	bool hasElse = false, hasAfter = false;
	double after = 0;
	bool done = false;
	int chosen = -1;
	Value value;
};

struct Sched {
	bool inited = false;
	std::deque<TaskRec *> readyQ[3]; // by effective priority: 0 low, 1 normal, 2 high
	unsigned long tick = 0;          // scheduling decisions: every 61st takes from the lowest non-empty queue (nothing starves)
	bool prioUsed = false;           // a task with a non-normal priority was spawned: only then does inheritance do any work
	std::multimap<std::pair<double, uint64_t>, TaskRec *> dls; // cancel_after deadlines
	bool anyReady() const { return !readyQ[0].empty() || !readyQ[1].empty() || !readyQ[2].empty(); }
	size_t readyCount() const { return readyQ[0].size() + readyQ[1].size() + readyQ[2].size(); }
	void pushReady(TaskRec *t) { readyQ[t->effPrio].push_back(t); }
	TaskRec *popReady() {
		int lvl = -1;
		if (++tick % 61 == 0) {
			for (int i = 0; i < 3; i++)
				if (!readyQ[i].empty()) {
					lvl = i;
					break;
				}
		}
		if (lvl < 0)
			for (int i = 2; i >= 0; i--)
				if (!readyQ[i].empty()) {
					lvl = i;
					break;
				}
		auto &q = readyQ[lvl];
		size_t pick = det && q.size() > 1 ? (size_t)(rng() % q.size()) : 0;
		TaskRec *n = q[pick];
		q.erase(q.begin() + pick);
		return n;
	}
	std::unordered_map<TaskRec *, TaskP> live;
	std::vector<TaskCtx *> ctxs;
	std::multimap<std::pair<double, uint64_t>, TaskRec *> timers;
	uint64_t timerSeq = 0;
	TaskRec *cur = nullptr;
	TaskP mainRec;
	int nextId = 0, spawnSeq = 0;
	bool det = false;
	unsigned long long seed = 0;
	std::mt19937_64 rng;
	double vclock = 0;
	std::chrono::steady_clock::time_point t0;
	size_t taskSlots = 2048; // 64 KB of 32-byte values
	long budget = 10000;
	double grace = 5.0;
	TaskRec *zombie = nullptr;
	TaskP zombieKeep; // the record of the task that just finished: it must outlive its last switch away, and is released by whoever runs next (reapZombie)
	int dtorBlocked = 0;
	std::vector<void *> stackPool;
	struct IoWait {
		TaskRec *t;
		int fd;
		bool write;
	};
	std::vector<IoWait> io; // tasks waiting for a descriptor (concWaitFd); the worker polls them when no task is ready
};
Sched &S() {
	static Sched *s = new Sched;
	return *s;
}

struct SyncObject : InstanceObject {
	enum Kind { TASK, CHANNEL, MUTEX, ATOMIC, SELECT, RWLOCK } kind;
	TaskP task;
	bool owner = false; // the handle spawn returned: its death at a scope exit joins the task
	std::shared_ptr<ChanRec> chan;
	std::shared_ptr<MutexRec> mtx;
	std::shared_ptr<RwRec> rw;
	std::shared_ptr<AtomicRec> atom;
	std::shared_ptr<SelRec> sel;
	SyncObject(ClassObject *k, Kind kd) : InstanceObject(k, false), kind(kd) {}
	~SyncObject() override;
};

ClassObject *g_threadCls = nullptr, *g_taskCls = nullptr, *g_chanCls = nullptr, *g_mutexCls = nullptr, *g_rwCls = nullptr, *g_atomicCls = nullptr, *g_selCls = nullptr;
std::vector<Value> g_classVals;
Value g_threadVal; // the `Thread` class value (Thread.start: a task with its own name and class; docs/concurrency-1.1-design.md 4.4)

SyncObject *asSync(const Value &v) {
	if (v.type != ValueType::INSTANCE)
		return nullptr;
	return dynamic_cast<SyncObject *>(v.ref.get());
}
Value makeInst(const std::shared_ptr<SyncObject> &o) {
	Value v;
	v.type = ValueType::INSTANCE;
	v.ref = o;
	return v;
}
[[noreturn]] void raise(const char *type, const std::string &msg, int l, int c) { throw makeError(type, msg, l, c); }

double nowSecs() {
	Sched &s = S();
	if (s.det)
		return s.vclock;
	return std::chrono::duration<double>(std::chrono::steady_clock::now() - s.t0).count();
}
std::string num(double d) {
	char b[64];
	snprintf(b, sizeof b, "%g", d);
	return b;
}

// ---------------------------------------------------------------- coroutines
void taskMain();
#ifdef _WIN32
VOID CALLBACK fiberEntry(PVOID) { char here = 0; S().cur->co.top = (uintptr_t)&here; taskMain(); }
#else
void trampoline() { char here = 0; S().cur->co.top = (uintptr_t)&here; taskMain(); }
#ifdef YL_ASAN_FIBERS
TaskRec *g_asanPrev = nullptr; // the coroutine that switched to the one now running: where its stack bounds are stored
void asanLanded(void *fake); // after a switch: tell ASan (defined below, needs TaskRec)
#endif
#endif
// The stack of a task is made at its first switch, half way between two tasks: no handler of the program can take an error there, so the program ends with a message instead of an abort
[[noreturn]] void noTaskStack() {
	std::cout.flush();
	std::cerr << "error[MemoryError]: cannot allocate the stack of a new task (too many tasks have started and not ended)\n\nProgram crashed: error code -3600000, process exit status 1\n";
	std::_Exit(1);
}
void coroPrepare(TaskRec *t) {
#ifdef _WIN32
	// Windows commits the pages of a stack one by one: with no memory left that fails in the middle of a running task and ends the process without a word. So look before, every 64th task
	static unsigned made = 0;
	if (++made % 64 == 0) {
		MEMORYSTATUSEX m;
		m.dwLength = sizeof m;
		if (GlobalMemoryStatusEx(&m) && m.ullAvailPageFile < (256u << 20)) noTaskStack();
	}
	t->co.fiber = CreateFiberEx(0, kCStack, FIBER_FLAG_FLOAT_SWITCH, fiberEntry, nullptr); // reserved, not committed: CreateFiber would take the whole 1 MB per task at once
	if (!t->co.fiber) noTaskStack();
#else
	Sched &s = S();
	void *stk;
	if (!s.stackPool.empty()) {
		stk = s.stackPool.back();
		s.stackPool.pop_back();
	} else {
		stk = mmap(nullptr, kCStack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS
#ifdef MAP_NORESERVE
												 | MAP_NORESERVE
#endif
												 ,
			-1, 0);
		if (stk == MAP_FAILED)
			noTaskStack();
	}
	getcontext(&t->co.uc);
	t->co.stack = stk;
	t->co.uc.uc_stack.ss_sp = stk;
	t->co.uc.uc_stack.ss_size = kCStack;
	t->co.uc.uc_link = nullptr;
	makecontext(&t->co.uc, (void (*)())trampoline, 0);
#endif
	t->co.made = true;
}
void coroFree(TaskRec *t) {
#ifdef _WIN32
	if (t->co.fiber)
		DeleteFiber(t->co.fiber);
	t->co.fiber = nullptr;
#else
	if (t->co.stack) {
		Sched &s = S();
		if (s.stackPool.size() < 64)
			s.stackPool.push_back(t->co.stack);
		else
			munmap(t->co.stack, kCStack);
		t->co.stack = nullptr;
	}
#endif
	t->co.made = false;
}

#if (defined(__GLIBCXX__) || defined(_LIBCPP_VERSION)) && !defined(_WIN32)
extern "C" void *__cxa_get_globals() noexcept;
struct EhG {
	void *caught;
	unsigned uncaught;
};
inline void ehSave(TaskRec *t) {
	auto *g = static_cast<EhG *>(__cxa_get_globals());
	t->eh.caught = g->caught;
	t->eh.uncaught = g->uncaught;
}
inline void ehLoad(TaskRec *t) {
	auto *g = static_cast<EhG *>(__cxa_get_globals());
	g->caught = t->eh.caught;
	g->uncaught = t->eh.uncaught;
}
#else
inline void ehSave(TaskRec *) {}
inline void ehLoad(TaskRec *) {}
#endif

#ifdef YL_ASAN_FIBERS
void asanLanded(void *fake) {
	const void *ob = nullptr;
	size_t os = 0;
	__sanitizer_finish_switch_fiber(fake, &ob, &os);
	if (g_asanPrev && !g_asanPrev->co.stack && !g_asanPrev->co.asanBottom) { // main: remember its stack for the way back
		g_asanPrev->co.asanBottom = ob;
		g_asanPrev->co.asanSize = os;
	}
}
#endif

void reapZombie() {
	Sched &s = S();
	if (s.zombie) {
		coroFree(s.zombie);
		s.zombie = nullptr;
		TaskP gone = std::move(s.zombieKeep); // the last holder of a task nobody has a handle to: its result and its destructors go now (N10: a local kept here never died, finishTask does not return)
		gone.reset();
	}
}

// Give the worker to `n`. The caller has already put itself where it belongs (a wait list, the ready queue, or Done).
void switchTo(TaskRec *n) {
	Sched &s = S();
	TaskRec *from = s.cur;
	if (n == from)
		return;
	ehSave(from);
	TaskHot out = g_hot;
	from->ctx->saved = out;
	s.cur = n;
	g_taskCtx = n->ctx;
	g_hot = n->ctx->saved;
	g_hot.gcHead = out.gcHead; // one heap, one collector list for every task
	g_hot.gcAllocCount = out.gcAllocCount;
	g_hot.gcDeleteCount = out.gcDeleteCount;
	g_hot.gcCursor = out.gcCursor;
	g_hot.gcKillTarget = out.gcKillTarget;
	ehLoad(n);
	if (!n->co.made)
		coroPrepare(n);
#ifdef YL_ASAN_FIBERS
	{
		g_asanPrev = from;
		__sanitizer_start_switch_fiber(from->st == TaskRec::Done ? nullptr : &from->co.asanFake, n->co.stack ? n->co.stack : n->co.asanBottom, n->co.stack ? kCStack : n->co.asanSize);
	}
#endif
	n->st = TaskRec::Running;
#ifdef _WIN32
	SwitchToFiber(n->co.fiber);
#else
	swapcontext(&from->co.uc, &n->co.uc);
#ifdef YL_ASAN_FIBERS
	asanLanded(S().cur->co.asanFake); // resumed: `from` runs again (S().cur is it)
#endif
#endif
	reapZombie();
}

void addTimer(TaskRec *t, double deadline) {
	Sched &s = S();
	t->timerIt = s.timers.emplace(std::make_pair(deadline, s.timerSeq++), t);
	t->hasTimer = true;
}
void dropTimer(TaskRec *t) {
	if (t->hasTimer) {
		S().timers.erase(t->timerIt);
		t->hasTimer = false;
	}
}
void makeReady(TaskRec *t, Wake why) {
	if (t->st != TaskRec::Blocked)
		return;
	dropTimer(t);
	if (t->ioWait) {
		auto &io = S().io;
		io.erase(std::remove_if(io.begin(), io.end(), [t](const Sched::IoWait &w) { return w.t == t; }), io.end());
		t->ioWait = false;
	}
	t->wake = why;
	t->st = TaskRec::Ready;
	S().pushReady(t);
}

// wake the tasks whose descriptor is ready; waits at most `timeout` seconds (< 0: for ever, 0: just look). poll(2), WSAPoll on Windows (sockets only; before Windows 10 2004 it does not report a refused connect)
void pollIo(double timeout) {
	Sched &s = S();
	if (s.io.empty())
		return;
	std::vector<pollfd> fds;
	fds.reserve(s.io.size());
	for (auto &w : s.io)
		fds.push_back(ioPollfd(w.fd, w.write));
	int ms = timeout < 0 ? -1 : (int)std::min(timeout * 1000.0 + 0.999, 2e9);
	if (sysPoll(fds.data(), (nfds_t)fds.size(), ms) <= 0)
		return;
	std::vector<TaskRec *> woken;
	for (size_t i = 0; i < fds.size(); i++)
		if (fds[i].revents)
			woken.push_back(s.io[i].t);
	for (TaskRec *t : woken)
		makeReady(t, Wake::Woken);
}

std::string taskLabel(TaskRec *t) { return "task '" + t->name + "'"; }
std::string blockedList() {
	Sched &s = S();
	std::vector<TaskRec *> bl;
	for (auto &kv : s.live)
		if (kv.first->st == TaskRec::Blocked)
			bl.push_back(kv.first);
	std::sort(bl.begin(), bl.end(), [](TaskRec *a, TaskRec *b) { return a->id < b->id; });
	std::string r;
	for (TaskRec *t : bl)
		r += (r.empty() ? "" : "; ") + t->name + " (line " + std::to_string(t->waitLine) + ") in " + t->waitWhat;
	return r;
}

// the time of the next wait timer or cancel_after deadline, or -1
double nextDue() {
	Sched &s = S();
	double d = -1;
	if (!s.timers.empty())
		d = s.timers.begin()->first.first;
	if (!s.dls.empty() && (d < 0 || s.dls.begin()->first.first < d))
		d = s.dls.begin()->first.first;
	return d;
}
void cancelTask(TaskRec *t);
// timers whose time has come: a waiting task wakes with Timeout; a deadline cancels its task (as `t.cancel()`, but the error is a DeadlineError)
void fireDue(double nowT) {
	Sched &s = S();
	while (!s.timers.empty() && s.timers.begin()->first.first <= nowT)
		makeReady(s.timers.begin()->second, Wake::Timeout);
	while (!s.dls.empty() && s.dls.begin()->first.first <= nowT) {
		TaskRec *t = s.dls.begin()->second;
		s.dls.erase(s.dls.begin());
		t->hasDl = false;
		if (t->st != TaskRec::Done && !t->cancelReq) {
			t->deadlineHit = true;
			cancelTask(t);
		}
	}
}

// Nothing is ready: advance the clock to the next timer, or find that nothing can ever run.
void runNext() {
	Sched &s = S();
	for (;;) {
		if (!s.io.empty() && !s.det)
			pollIo(0); // a task may be ready to read
		if (s.anyReady()) {
			TaskRec *n = s.popReady();
			if (n == s.cur) {
				n->st = TaskRec::Running;
				return;
			}
			switchTo(n);
			return;
		}
		if (!s.io.empty() && !s.det) { // nothing to run: wait for a descriptor, or for the next timer
			pollIo(nextDue() < 0 ? -1 : std::max(0.0, nextDue() - nowSecs()));
			fireDue(nowSecs());
			continue;
		}
		if (nextDue() >= 0) {
			double dl = nextDue();
			if (s.det)
				s.vclock = std::max(s.vclock, dl);
			else {
				double d = dl - nowSecs();
				if (d > 0)
					std::this_thread::sleep_for(std::chrono::duration<double>(std::min(d, 1e6))); // (infinity does not fit the clock: the loop looks again)
			}
			fireDue(nowSecs());
			continue;
		}
		// quiescence: every task is blocked and nothing external can wake one
		TaskRec *victim = nullptr;
		if (s.mainRec && s.mainRec->st == TaskRec::Blocked)
			victim = s.mainRec.get();
		else {
			for (auto &kv : s.live)
				if (kv.first->st == TaskRec::Blocked && (!victim || kv.first->id < victim->id))
					victim = kv.first;
		}
		if (!victim) { // nothing alive and nothing blocked: the finishing task was the last
			fprintf(stderr, "internal error: the scheduler has no task to run\n");
			std::abort();
		}
		victim->wakeMsg = "all tasks are blocked and no timer, I/O or thread can wake them: " + blockedList();
		makeReady(victim, Wake::Deadlock);
	}
}

// the tasks a blocked task waits for: the joined task, the holder of a Mutex, the holders of a RwLock (they change at every hand-off, so this is read when needed)
void waitTargets(TaskRec *t, std::vector<TaskRec *> &out);
// ---- priorities (docs/concurrency-1.1-design.md 4.3, design 12.4). The effective level of a task is the maximum of its base level and the
// effective level of every blocked task that waits for something it holds; it is recomputed at every change of the wait graph. Nothing
// here runs in a program that never spawned a task with a non-normal level (Sched::prioUsed).
void setEff(TaskRec *x, int p) {
	if (x->effPrio == p)
		return;
	if (x->st == TaskRec::Ready) { // queued again at the new level
		auto &q = S().readyQ[x->effPrio];
		auto it = std::find(q.begin(), q.end(), x);
		if (it != q.end())
			q.erase(it);
		x->effPrio = p;
		S().pushReady(x);
		return;
	}
	x->effPrio = p;
}
void prioRaise(TaskRec *x, int p, int depth = 0) {
	if (x->effPrio >= p || depth > 1024)
		return;
	setEff(x, p);
	if (x->st == TaskRec::Blocked) {
		std::vector<TaskRec *> tg;
		waitTargets(x, tg);
		for (TaskRec *y : tg)
			prioRaise(y, p, depth + 1);
	}
}
void prioRecompute(TaskRec *x, int depth = 0) {
	Sched &s = S();
	if (depth > 1024)
		return;
	int want = x->basePrio;
	std::vector<TaskRec *> tg;
	for (auto &kv : s.live) {
		TaskRec *w = kv.first;
		if (w->st != TaskRec::Blocked || w->effPrio <= want)
			continue;
		tg.clear();
		waitTargets(w, tg);
		if (std::find(tg.begin(), tg.end(), x) != tg.end())
			want = w->effPrio;
	}
	if (want == x->effPrio)
		return;
	const bool raised = want > x->effPrio;
	setEff(x, want);
	if (x->st == TaskRec::Blocked) {
		tg.clear();
		waitTargets(x, tg);
		for (TaskRec *y : tg) {
			if (raised)
				prioRaise(y, want, depth + 1);
			else
				prioRecompute(y, depth + 1);
		}
	}
}
bool aliveTask(TaskRec *y) { return S().live.count(y) > 0; }

// the current task stops until woken (or the timeout, in seconds, passes: timeout < 0 waits for ever)
// scopeEnd: a scope waits for its own tasks, however long they take
Wake park(const char *what, int line, double timeout = -1, bool scopeEnd = false) {
	Sched &s = S();
	TaskRec *t = s.cur;
	t->graceWait = false;
	t->scopeWait = scopeEnd;
	if (g_hot.shielded && t->cancelReq && !scopeEnd) { // cleanup of a cancelled task may wait, but only up to --cleanup-grace seconds
		const double left = std::max(0.0, t->shieldSince + s.grace - nowSecs());
		if (timeout < 0 || timeout > left) {
			timeout = left;
			t->graceWait = true;
		}
	}
	t->st = TaskRec::Blocked;
	t->waitWhat = what;
	t->waitLine = line;
	t->wake = Wake::None;
	if (timeout >= 0)
		addTimer(t, nowSecs() + timeout);
	std::vector<TaskRec *> tg;
	if (s.prioUsed) {
		waitTargets(t, tg);
		for (TaskRec *y : tg)
			prioRaise(y, t->effPrio);
	}
	runNext();
	t->waitWhat.clear();
	t->waitOn = nullptr;
	t->waitMtx = nullptr;
	t->waitRw = nullptr;
	t->waitIsLock = false;
	if (s.prioUsed)
		for (TaskRec *y : tg) // this wait is over (woken, timed out, cancelled): what the holders held for it ends
			if (aliveTask(y) && y->effPrio > y->basePrio)
				prioRecompute(y);
	if (t->graceWait && t->wake == Wake::Timeout) {
		t->wake = Wake::Cancelled;
		t->graceOver = what;
	}
	return t->wake;
}

void ensureInit() {
	Sched &s = S();
	if (s.inited)
		return;
	s.inited = true;
	s.t0 = std::chrono::steady_clock::now();
	if (s.det)
		s.rng.seed(s.seed);
	auto m = std::make_shared<TaskRec>();
	m->id = s.nextId++;
	m->name = "main";
	m->st = TaskRec::Running;
	m->ctx = &taskCtx();
#ifdef _WIN32
	m->co.fiber = ConvertThreadToFiber(nullptr);
#endif
	m->co.made = true;
	s.cur = m.get();
	s.mainRec = m;
	s.live[m.get()] = m;
	s.ctxs.push_back(m->ctx);
	g_allCtx = &s.ctxs;
}

// deterministic mode: every sync operation may hand the worker to another ready task
void syncPoint() {
	Sched &s = S();
	if (!s.det || !s.anyReady())
		return;
	if (s.rng() & 1) {
		TaskRec *t = s.cur;
		t->st = TaskRec::Ready;
		s.pushReady(t);
		runNext();
	}
}

[[noreturn]] void cleanupOver(TaskRec *t, const std::string &what, int l) { // the cleanup grace is used up: cancelled again, now for good
	g_hot.shielded = false;
	t->graceOver = nullptr;
	raise("CancelledError", "cleanup did not finish within " + num(S().grace) + " s: " + taskLabel(t) + " is blocked in " + what, l, 0);
}
// what the running task does from here on is cleanup: a cancellation, also one that comes later (cancelTask), does not cut its waits until the grace time is over
void shieldOn() {
	if (g_hot.shielded)
		return;
	g_hot.shielded = true;
	if (S().cur->cancelReq)
		S().cur->shieldSince = nowSecs();
}
void shieldOff() {
	g_hot.shielded = false;
	if (S().cur->cancelReq && !S().cur->cancelSeen)
		g_hot.backedgeBudget = 0; // the cancellation came during the cleanup: it is raised at the next wait or loop turn
}
bool isCancel(const LangError &e) { return e.type == "CancelledError" || e.type == "DeadlineError"; }
[[noreturn]] void throwCancelled(int l) {
	TaskRec *t = S().cur;
	if (t->graceOver)
		cleanupOver(t, t->graceOver, l);
	t->cancelSeen = true;
	shieldOn(); // the objects and scopes that this error leaves, then its handler (mergeUnwoundImpl)
	if (t->deadlineHit)
		raise("DeadlineError", "task '" + t->name + "' hit its deadline (cancel_after " + num(t->dlSecs) + " s)", l, 0);
	raise("CancelledError", "task '" + t->name + "' was cancelled", l, 0);
}
void checkCancel(int l) {
	TaskRec *t = S().cur;
	if (!t->cancelReq)
		return;
	if (g_hot.shielded) {
		if (nowSecs() - t->shieldSince <= S().grace)
			return;
		cleanupOver(t, t->waitWhat.empty() ? "cleanup" : t->waitWhat, l);
	}
	throwCancelled(l);
}
// the error of a wake that is not the one the caller waited for
[[noreturn]] void throwWake(Wake w, const std::string &timeoutMsg, int l, int c) {
	TaskRec *t = S().cur;
	switch (w) {
	case Wake::Timeout: raise("TimeoutError", timeoutMsg, l, c);
	case Wake::Cancelled: throwCancelled(l);
	case Wake::Deadlock: raise("DeadlockError", t->wakeMsg, l, c);
	default: raise("InternalError", "task woken for no reason", l, c);
	}
}

void cancelTask(TaskRec *t) {
	if (t->st == TaskRec::Done)
		return;
	const bool first = !t->cancelReq, blocked = t->st == TaskRec::Blocked;
	t->cancelReq = true;
	for (auto &w : t->children)
		if (auto c = w.lock())
			cancelTask(c.get());
	if (!(t == S().cur ? g_hot : t->ctx->saved).shielded) {
		if (blocked)
			makeReady(t, Wake::Cancelled);
	} else if (first) { // it is cleaning up: its wait goes on, but from now on only for the grace time
		t->shieldSince = nowSecs();
		const double end = t->shieldSince + S().grace;
		if (blocked && !t->scopeWait && (!t->hasTimer || t->timerIt->first.first > end)) {
			dropTimer(t);
			addTimer(t, end);
			t->graceWait = true;
		}
	}
}

// ---------------------------------------------------------------- transfer: what may cross a task boundary, and the copy
[[noreturn]] void transferFail(const std::string &msg) { throw TransferError(msg, 0, 0); }
std::string describeKind(const Value &v) {
	switch (v.type) {
	case ValueType::LIST: return "a list";
	case ValueType::DICT: return "a dict";
	case ValueType::SET: return "a set";
	case ValueType::TUPLE: return "a tuple";
	case ValueType::VECTOR: return "a vector";
	case ValueType::STRING: return "a string";
	case ValueType::INSTANCE: return "an object";
	default: return std::string("a ") + typeName(v.type);
	}
}
void checkWalk(const Value &v, std::unordered_set<const HeapObject *> &seen, bool frozen, int depth) {
	if (!v.ref || depth > 5000)
		return;
	if (!seen.insert(v.ref.get()).second)
		return;
	switch (v.type) {
	case ValueType::FILE:
		transferFail("a FileStream cannot cross a task: it belongs to the task that opened it (open the file inside the task)");
	case ValueType::LIST:
		for (auto &e : static_cast<ListObject *>(v.ref.get())->elements)
			checkWalk(e, seen, frozen, depth + 1);
		break;
	case ValueType::TUPLE:
		for (auto &e : static_cast<TupleObject *>(v.ref.get())->elements)
			checkWalk(e, seen, frozen, depth + 1);
		break;
	case ValueType::VECTOR:
		for (auto &e : static_cast<VectorObject *>(v.ref.get())->elements)
			checkWalk(e, seen, frozen, depth + 1);
		break;
	case ValueType::SET:
		for (auto &e : static_cast<SetObject *>(v.ref.get())->elements)
			checkWalk(e, seen, frozen, depth + 1);
		break;
	case ValueType::DICT:
		for (auto &kv : static_cast<DictObject *>(v.ref.get())->items) {
			checkWalk(kv.first, seen, frozen, depth + 1);
			checkWalk(kv.second, seen, frozen, depth + 1);
		}
		break;
	case ValueType::INSTANCE: {
		if (asSync(v))
			break;
		auto *inst = static_cast<InstanceObject *>(v.ref.get());
		if (frozen && (inst->klass->hasDestructor() || inst->klass->hasCopyHook()))
			transferFail("a frozen graph shared between tasks cannot hold an object of class '" + inst->klass->name + "': it has " + (inst->klass->hasDestructor() ? "__destruct__" : "__copy__") + " (hooked objects are copied, never shared)");
		for (auto &kv : inst->fields)
			checkWalk(kv.second, seen, frozen, depth + 1);
		break;
	}
	case ValueType::FUNCTION: {
		auto *f = static_cast<FunctionObject *>(v.ref.get());
		for (size_t i = 0; i < f->captured.size(); i++) {
			if (f->captured[i].type == ValueType::REFERENCE) {
				std::string nm = f->chunk && i < f->chunk->captureNames.size() ? f->chunk->captureNames[i] : "?";
				transferFail("closure captures '" + nm + "' by reference (@" + nm + "); a closure that leaves its task must capture by value or '@const' of a frozen value");
			}
			checkWalk(f->captured[i], seen, frozen, depth + 1);
		}
		break;
	}
	case ValueType::NATIVE_FUNCTION:
		for (auto &h : static_cast<NativeFunctionObject *>(v.ref.get())->held)
			checkWalk(h, seen, frozen, depth + 1);
		break;
	default:
		break;
	}
}
void checkTransferable(const Value &v, bool frozen = false) {
	std::unordered_set<const HeapObject *> seen;
	checkWalk(v, seen, frozen, 0);
}

Value copyGraph(const Value &v) {
	struct Flag {
		bool old;
		Flag() : old(g_transferCopy) { g_transferCopy = true; }
		~Flag() { g_transferCopy = old; }
	} f;
	Value c = deepCopy(v);
	c.isConst = false;
	c.isLocked = false;
	return c;
}
// the object whose __copy__ must not run: a value that nothing else holds is moved, not copied (ruling 3: only a binding of an object
// something else holds runs the hook), so a temporary sent through a channel, or a capture the closure already copied, runs no second hook
const HeapObject *g_noHookFor = nullptr;
// a value leaves its task: shared when frozen, else a deep copy; a reference or a closure holding one is refused
Value transferOut(const Value &v0) {
	struct SkipHook {
		const HeapObject *old;
		explicit SkipHook(const HeapObject *o) : old(g_noHookFor) { g_noHookFor = o; }
		~SkipHook() { g_noHookFor = old; }
	};
	const bool unique = v0.ref && v0.type == ValueType::INSTANCE && v0.ref.use_count() <= 1;
	SkipHook skip(unique ? v0.ref.get() : g_noHookFor);
	Value v = v0;
	while (v.type == ValueType::REFERENCE) {
		Value *p = v.get_ptr_safe();
		if (!p)
			break;
		v = *p;
	}
	if (v.type == ValueType::INT || v.type == ValueType::FLOAT || v.type == ValueType::BOOL || v.type == ValueType::FIXED || v.type == ValueType::NONE || v.type == ValueType::NOTYPE || !v.ref)
		return v;
	checkTransferable(v);
	return copyGraph(v);
}
Value cloneClosure(const Value &fnv, const std::vector<Value> &captured) {
	auto *t = static_cast<FunctionObject *>(fnv.ref.get());
	auto *fo = new FunctionObject(t->params, t->returnType, t->defaultRetArgs, t->returnsConst, t->body, nullptr, t->isCached, t->chunk, t->returnsRef);
	fo->returnSpec = t->returnSpec;
	fo->defaultRetChunks = t->defaultRetChunks;
	fo->name = t->name;
	fo->owner = t->owner;
	fo->module = t->module;
	fo->origin = t->origin ? t->origin : fnv.ref;
	fo->captureSlots = t->captureSlots;
	fo->captured = captured;
	Value r;
	r.type = ValueType::FUNCTION;
	r.ref = std::shared_ptr<HeapObject>(fo);
	return r;
}
// the capture rules of a task (design 3.1): `x` / `$x` a copy, `@const x` shares a frozen value, `@sync` shares the handle, other `@x` is refused
Value transferCapture(const Value &cv, const std::string &name) {
	if (cv.type != ValueType::REFERENCE)
		return transferOut(cv);
	Value *p = cv.get_ptr_safe();
	if (!p)
		raise("ReferenceError", "captured reference '" + name + "' is dead", 0, 0);
	if (asSync(*p))
		return *p;
	if (cv.isConst || p->isConst) {
		checkTransferable(*p, true);
		Value r = *p;
		r.isConst = true;
		return r;
	}
	transferFail("cannot capture '" + name + "' by reference into a task: it is " + describeKind(*p) + "; only Mutex, RwLock, Atomic, Channel, Task or a 'let const' value can be shared (capture '" + name + "' to give the task a copy)");
}
Value transferFunction(const Value &fnv, bool direct = false) {
	auto *f = static_cast<FunctionObject *>(fnv.ref.get());
	if (f->captured.empty())
		return fnv; // a named function, or a lambda without captures: always fine
	std::vector<Value> cap;
	for (size_t i = 0; i < f->captured.size(); i++) {
		const std::string nm = f->chunk && i < f->chunk->captureNames.size() ? f->chunk->captureNames[i] : "?";
		const Value &cv = f->captured[i];
		if (cv.type == ValueType::REFERENCE) {
			Value *p = cv.get_ptr_safe();
			if (p && !asSync(*p) && !(cv.isConst || p->isConst) && !direct)
				transferFail("closure captures '" + nm + "' by reference (@" + nm + "); a closure that leaves its task must capture by value or '@const' of a frozen value");
		}
		cap.push_back(transferCapture(cv, nm));
	}
	return cloneClosure(fnv, cap);
}

bool transferHookImpl(const Value &v, Value &out) {
	if (v.type == ValueType::FUNCTION) {
		auto *f = static_cast<FunctionObject *>(v.ref.get());
		if (f->captured.empty())
			return false;
		out = transferFunction(v);
		return true;
	}
	if (asSync(v)) {
		out = v;
		return true;
	}
	auto *inst = static_cast<InstanceObject *>(v.ref.get());
	if (inst->klass->hasDestructor()) // an object of a C++ library that owns a resource (a socket, a window): shared, as its copies would name the same resource and the first one to die would close it
		for (auto *c : inst->klass->mro)
			if (auto d = c->methods.find("__destruct__"); d != c->methods.end()) {
				if (d->second.func.type == ValueType::NATIVE_FUNCTION) { out = v; return true; }
				break;
			}
	if (v.ref.get() != g_noHookFor && inst->klass->hasCopyHook() && !taskCtx().activeVMs.empty()) { // __copy__ runs once, in the sender (design 10.3: a hooked type is never moved)
		VM *vm = taskCtx().activeVMs.front();
		auto r = tryCastDunder(v, "__copy__", 0, 0, vm->globals, vm->methodResolver, vm->importResolver);
		if (r.first && r.second.type == ValueType::INSTANCE) {
			out = r.second;
			return true;
		}
	}
	return false;
}

// ---------------------------------------------------------------- Task.each / Task.map / Task.fold
// At one worker these are a plain loop in the calling task (docs/concurrency-1.1-design.md 4.2): the same checks, the same results and the
// same order as the parallel form will give (map: index order; each and fold: in order here), no task is created.
Value callFn(const Value &fn, const std::vector<Value> &args, int l, int c) {
	VM *cur = taskCtx().activeVMs.empty() ? nullptr : taskCtx().activeVMs.back();
	if (!cur)
		throw InternalError("Task.each/map/fold outside a running program", l, c);
	Value r = callNested(cur->globals, cur->methodResolver, cur->importResolver, fn, args.data(), args.size(), l, c);
	return r.type == ValueType::NOTYPE ? Value::None() : r;
}
bool isScalarValue(const Value &v) {
	return v.type == ValueType::INT || v.type == ValueType::FLOAT || v.type == ValueType::BOOL || v.type == ValueType::FIXED || v.type == ValueType::NONE || v.type == ValueType::STRING;
}
// the function of Task.each/map/fold: it runs for the elements as if on helper tasks, so a closure that holds a reference to a local is refused like in spawn
Value eachFunction(const Value &f, const char *what, int l, int c) {
	Value fn = f;
	while (fn.type == ValueType::REFERENCE && fn.get_ptr_safe())
		fn = *fn.get_ptr_safe();
	if (fn.type != ValueType::FUNCTION && fn.type != ValueType::NATIVE_FUNCTION && fn.type != ValueType::OVERLOAD)
		throw TypeError(std::string("Task.") + what + " needs a function, got " + typeName(fn.type) + "()", l, c);
	return fn.type == ValueType::FUNCTION ? transferFunction(fn) : fn;
}
// the elements the function sees: a `let const` list as it is, a list or tuple of scalars as it is (nobody else can change it while the caller waits), anything else a
// deep copy made once (a TransferError for what cannot cross); each element goes to the function as a read-only value
std::vector<Value> eachItems(const Value &items0, const char *what, int l, int c) {
	Value items = items0;
	while (items.type == ValueType::REFERENCE && items.get_ptr_safe())
		items = *items.get_ptr_safe();
	if (items.type != ValueType::LIST && items.type != ValueType::TUPLE)
		throw TypeError(std::string("Task.") + what + " takes a list or a tuple, got " + typeName(items.type) + "()", l, c);
	const std::vector<Value> &src = items.type == ValueType::LIST ? static_cast<ListObject *>(items.ref.get())->elements : static_cast<TupleObject *>(items.ref.get())->elements;
	bool scalar = true;
	if (!items.isConst)
		for (auto &e : src)
			if (!isScalarValue(e)) {
				scalar = false;
				break;
			}
	std::vector<Value> out;
	if (items.isConst || scalar)
		out = src;
	else {
		Value cp = transferOut(items);
		out = cp.type == ValueType::LIST ? static_cast<ListObject *>(cp.ref.get())->elements : static_cast<TupleObject *>(cp.ref.get())->elements;
	}
	for (auto &e : out)
		e.isConst = true;
	return out;
}
void eachStep(int l) {
	checkCancel(l);
	syncPoint();
}

// ---------------------------------------------------------------- tasks
struct JoinGuard {
	int &n;
	explicit JoinGuard(int &x) : n(x) { n++; }
	~JoinGuard() { n--; }
};

std::shared_ptr<SyncObject> makeTaskHandle(const TaskP &t, bool owner, ClassObject *cls = nullptr) {
	auto h = std::make_shared<SyncObject>(cls ? cls : g_taskCls, SyncObject::TASK);
	h->task = t;
	h->owner = owner;
	h->fields["id"] = Value::Int(t->id);
	h->fields["name"] = Value::String(t->name);
	return h;
}

void finishTask(TaskRec *t) {
	Sched &s = S();
	if (t->hasDl) {
		s.dls.erase(t->dlIt);
		t->hasDl = false;
	}
	t->fn = Value(); // before the task counts as done: the release of a library object that it captured may wait (a connection that says goodbye)
	t->args.clear();
	t->st = TaskRec::Done;
	for (TaskRec *j : t->joiners)
		if (j->waitOn == t)
			makeReady(j, Wake::Woken);
	t->joiners.clear();
	t->globals.reset();
	t->methodResolver = nullptr;
	t->importResolver = nullptr;
	// leave the collector's root list
	for (size_t i = 0; i < s.ctxs.size(); i++)
		if (s.ctxs[i] == t->ctx) {
			s.ctxs.erase(s.ctxs.begin() + i);
			break;
		}
	s.zombieKeep = std::move(s.live[t]); // the record lives on while a handle holds it; else it dies in reapZombie
	s.live.erase(t);
	s.zombie = t; // its stack is freed by whoever runs next
	t->ctx->activeVMs.clear();
	runNext();
	std::abort(); // a finished task is never resumed
}

void taskBody(TaskRec *t) {
	try {
		VM vm(S().taskSlots);
		vm.taskRoot = true;
		vm.globals = t->globals;
		vm.homeGlobals = t->globals;
		vm.methodResolver = t->methodResolver;
		vm.importResolver = t->importResolver;
		vm.moduleDir = t->moduleDir;
		if (t->cancelReq) { // cancelled before it ever ran
			t->cancelledEnd = true;
			t->err.reset(new LangError(makeError("CancelledError", "task '" + t->name + "' was cancelled before it started", t->line, 0)));
			t->args.clear(); // its copies of the arguments die here, where a __destruct__ has a VM to run on
			return;
		}
		Chunk ch;
		auto pushConst = [&](const Value &v) {
			int i = ch.addConstant(v);
			if (i > 255)
				throw RangeError("a task takes at most 250 arguments", t->line, 0);
			ch.write(OpCode::OP_CONSTANT, t->line, 0);
			ch.write((uint8_t)i, t->line, 0);
		};
		if (t->args.size() > 250)
			throw RangeError("a task takes at most 250 arguments", t->line, 0);
		const uint8_t argc = (uint8_t)t->args.size();
		vm.stack.insert(vm.stack.end(), std::make_move_iterator(t->args.begin()), std::make_move_iterator(t->args.end())); // the task owns them alone, so binding them to the parameters runs no second __copy__
		t->args.clear();
		pushConst(t->fn);
		ch.write(OpCode::OP_CALL, t->line, 0);
		ch.write(argc, t->line, 0);
		ch.write(OpCode::OP_RETURN, t->line, 0);
		vm.run(ch);
		Value r = vm.stack.empty() ? Value::None() : vm.stack.back();
		vm.stack.clear();
		if (r.type == ValueType::REFERENCE)
			transferFail("a task cannot return a reference: it belongs to the task and dies with it (return the value, not '@')");
		t->result = r.type == ValueType::NOTYPE ? Value::None() : transferOut(r);
	} catch (LangError &e) {
		if (errorTypeMatches(e.type, "CancelledError"))
			t->cancelledEnd = true;
		else
			t->failed = true;
		// an error whose fields cannot cross becomes TaskFailedError
		if (e.payload && e.payload->type == ValueType::INSTANCE) {
			try {
				checkTransferable(Value::FromExisting(e.payload, ValueType::INSTANCE));
			} catch (LangError &te) {
				LangError tf = makeError("TaskFailedError", "task '" + t->name + "' failed with " + e.type, e.line, e.col);
				t->err.reset(new LangError(tf));
				return;
			}
		}
		t->err.reset(new LangError(e));
		if (t->detached && t->failed) {
			t->taken = true;
			fflush(stdout);
			fprintf(stderr, "error in detached %s: %s: %s\n", t->name.c_str(), e.type.c_str(), e.message.c_str());
		}
	} catch (std::exception &e) {
		t->failed = true;
		bool memory = dynamic_cast<std::bad_alloc *>(&e) != nullptr;
		t->err.reset(new LangError(makeError(memory ? "MemoryError" : "InternalError", memory ? "out of memory" : e.what(), t->line, 0)));
	}
}

void taskMain() {
	reapZombie();
	TaskRec *t = S().cur;
#ifdef YL_ASAN_FIBERS
	asanLanded(nullptr); // a new coroutine starts on its own stack
#endif
	taskBody(t);
	finishTask(t);
}

// block until `t` is Done; false: abandoned because the whole program is deadlocked (cur stays unharmed)
Wake waitDone(TaskRec *t, int line, bool scopeEnd = false) {
	TaskRec *me = S().cur;
	while (t->st != TaskRec::Done) {
		me->waitOn = t;
		t->joiners.push_back(me);
		Wake w = park("Task.join", line, -1, scopeEnd);
		auto &j = t->joiners;
		j.erase(std::remove(j.begin(), j.end(), me), j.end());
		if (w != Wake::Woken)
			return w;
	}
	return Wake::Woken;
}

void waitTargets(TaskRec *t, std::vector<TaskRec *> &out) {
	if (t->waitMtx) {
		if (TaskRec *h = t->waitMtx->holder)
			out.push_back(h);
	} else if (t->waitRw) {
		if (t->waitRw->writer)
			out.push_back(t->waitRw->writer);
		else
			for (TaskRec *r : t->waitRw->readers)
				if (std::find(out.begin(), out.end(), r) == out.end())
					out.push_back(r);
	} else if (t->waitOn)
		out.push_back(t->waitOn);
}
std::string waitEdge(TaskRec *t, TaskRec *to) {
	return std::string(t->waitIsLock ? "waits for a lock held by " : "waits to join ") + "task '" + to->name + "'";
}
// a wait for one of `targets` by the current task would close a cycle: the message, else ""
std::string cycleMessage(const std::vector<TaskRec *> &targets, bool isLock, int line) {
	TaskRec *me = S().cur;
	// depth-first walk of the wait graph from the targets; `via` remembers the way back to find the chain
	std::unordered_map<TaskRec *, TaskRec *> via;
	std::vector<TaskRec *> stack;
	for (auto it = targets.rbegin(); it != targets.rend(); ++it) {
		via.emplace(*it, nullptr);
		stack.push_back(*it);
	}
	bool found = false;
	size_t steps = 0;
	std::vector<TaskRec *> tg;
	while (!stack.empty() && !found) {
		TaskRec *t = stack.back();
		stack.pop_back();
		if (t == me) {
			found = true;
			break;
		}
		if (t->st != TaskRec::Blocked || ++steps > 100000)
			continue;
		tg.clear();
		waitTargets(t, tg);
		for (auto it = tg.rbegin(); it != tg.rend(); ++it)
			if (via.emplace(*it, t).second)
				stack.push_back(*it);
	}
	if (!found)
		return "";
	std::vector<TaskRec *> chain; // from the first target to me
	for (TaskRec *t = me; t; t = via[t])
		chain.push_back(t);
	std::reverse(chain.begin(), chain.end());
	TaskRec *target = chain[0];
	std::string msg = "task '" + me->name + "' (line " + std::to_string(line) + ") " + (isLock ? "waits for a lock held by task '" : "waits to join task '") + target->name + "'";
	if (target->st == TaskRec::Blocked)
		msg += " (line " + std::to_string(target->waitLine) + ")";
	for (size_t i = 1; i < chain.size(); i++)
		msg += ", which " + waitEdge(chain[i - 1], chain[i]);
	return msg;
}

Value joinTask(const TaskP &t, int l, int c) {
	Sched &s = S();
	TaskRec *me = s.cur;
	checkCancel(l);
	syncPoint();
	if (t.get() == me)
		raise("DeadlockError", "task '" + me->name + "' (line " + std::to_string(l) + ") waits to join itself", l, c);
	if (t->st != TaskRec::Done) {
		std::string cyc = cycleMessage({t.get()}, false, l);
		if (!cyc.empty())
			raise("DeadlockError", cyc, l, c);
		Wake w = waitDone(t.get(), l);
		if (w != Wake::Woken)
			throwWake(w, "join timed out", l, c);
	}
	if (t->cancelledEnd) {
		if (me->cancelReq && !g_hot.shielded)
			throwCancelled(l);
		if (t->hasResult)
			raise("TaskFailedError", "task '" + t->name + "' was cancelled: it has no result", l, c);
		return Value::None();
	}
	if (t->failed) {
		t->taken = true;
		LangError e = *t->err;
		throw e;
	}
	return transferOut(t->result);
}

// the handle of a task died (its scope ended): join the task so no task outlives the scope that started it
void scopeExitJoin(const TaskP &t) {
	Sched &s = S();
	if (!s.inited || !s.cur || (t->st == TaskRec::Done && t->taken))
		return;
	TaskRec *me = s.cur;
	bool unwinding = std::uncaught_exceptions() > me->uncaught || g_hot.unwinding > 0;
	if (t->st != TaskRec::Done) {
		if (unwinding || g_hot.earlyExit)
			cancelTask(t.get()); // a scope that exits by an error, `return` or `break` cancels what still runs in it (design 12.6)
		JoinGuard g(s.dtorBlocked);
		Wake w = Wake::Woken;
		bool stay = false;
		while (t->st != TaskRec::Done) {
			w = waitDone(t.get(), 0, stay);
			if (w == Wake::Deadlock) {
				if (!unwinding) {
					me->scopeErrs.emplace_back(t->id, makeError("DeadlockError", me->wakeMsg, 0, 0));
					g_hot.pendingWarning = true;
				}
				return;
			}
			if (w == Wake::Cancelled) { // this task was cancelled, or the grace time of its cleanup is over: a scope still waits for its tasks (each of them has its own grace time)
				if (me->graceOver)
					g_hot.shielded = false;
				me->graceOver = nullptr;
				cancelTask(t.get());
				stay = true;
			}
		}
	}
	if (t->failed && !t->taken && !unwinding) {
		t->taken = true;
		me->scopeErrs.emplace_back(t->id, *t->err);
		g_hot.pendingWarning = true;
	} else if (t->failed && !t->taken && (g_hot.unwinding > 0 || g_hot.destructorDepth > 0)) { // the handler of the unwinding error (or the report of the failed __destruct__) will get these too
		t->taken = true;
		me->unwoundErrs.emplace_back(t->id, *t->err);
	} else
		t->taken = true;
}
SyncObject::~SyncObject() {
	if (kind == TASK && owner && task) {
		try {
			scopeExitJoin(task);
		} catch (...) {
		}
	}
}

// one AggregateError holding `errs` (message: the count and each "[Type: message]")
LangError makeAggregate(const std::vector<LangError> &errs) {
	auto cls = builtinClass("AggregateError");
	auto inst = std::make_shared<InstanceObject>(cls);
	std::vector<Value> list;
	list.reserve(errs.size());
	for (auto &e : errs)
		list.push_back(errorInstance(e));
	std::string msg = std::to_string(errs.size()) + " tasks failed:";
	for (auto &e : errs)
		msg += " [" + e.type + ": " + e.message + "]";
	LangError agg = makeError("AggregateError", msg, 0, 0);
	initErrorFields(inst.get());
	inst->fields["message"] = Value::String(msg);
	inst->fields["line"] = Value::Int(0);
	inst->fields["errors"] = Value::List(list);
	agg.payload = inst;
	return agg;
}

void raisePendingImpl() {
	Sched &s = S();
	if (!s.inited || !s.cur || s.cur->scopeErrs.empty())
		return;
	TaskRec *me = s.cur;
	auto errs = std::move(me->scopeErrs);
	me->scopeErrs.clear();
	if (!taskCtx().pendingDestructorWarning)
		g_hot.pendingWarning = false;
	std::sort(errs.begin(), errs.end(), [](auto &a, auto &b) { return a.first < b.first; }); // spawn order, not finish order
	if (errs.size() == 1)
		throw errs[0].second;
	std::vector<LangError> all;
	for (auto &e : errs)
		all.push_back(e.second);
	throw makeAggregate(all);
}

// an error unwinds scopes whose tasks failed meanwhile: [the error, the task errors in spawn order] (design 12.6); nothing changes without task errors
void mergeUnwoundImpl(LangError &e) {
	Sched &s = S();
	if (!s.inited || !s.cur)
		return;
	if (isCancel(e))
		shieldOn(); // its handler cleans up
	else if (!g_hot.shielded)
		shieldOff();
	if (s.cur->unwoundErrs.empty())
		return;
	auto errs = std::move(s.cur->unwoundErrs);
	s.cur->unwoundErrs.clear();
	std::sort(errs.begin(), errs.end(), [](auto &a, auto &b) { return a.first < b.first; });
	std::vector<LangError> all{e};
	for (auto &x : errs)
		all.push_back(x.second);
	e = makeAggregate(all);
}

// g_concDestructor
void destructorImpl(bool begin) {
	Sched &s = S();
	if (!s.inited || !s.cur)
		return;
	TaskRec *me = s.cur;
	if (begin) {
		me->held.push_back({std::move(me->scopeErrs), std::move(me->unwoundErrs), me->uncaught, g_hot.shielded});
		me->scopeErrs.clear();
		me->unwoundErrs.clear();
		me->uncaught = std::uncaught_exceptions();
		shieldOn(); // it may wait in a cancelled task, as a finally block may
	} else if (me->held.empty()) { // the first task of the program was started inside this destructor
		me->scopeErrs.clear();
		me->unwoundErrs.clear();
		shieldOff();
	} else {
		TaskRec::Held h = std::move(me->held.back());
		me->held.pop_back();
		me->scopeErrs = std::move(h.scopeErrs);
		me->unwoundErrs = std::move(h.unwoundErrs);
		me->uncaught = h.uncaught;
		if (!h.shielded)
			shieldOff();
	}
}

Value spawnImpl(const std::vector<Value> &a, int l, int c, bool direct, int prio = -1, bool thread = false, bool detached = false) {
	ensureInit();
	Sched &s = S();
	if (a.empty())
		throw MissingArgumentError("spawn needs a function", l, c);
	Value fn = a[0];
	while (fn.type == ValueType::REFERENCE && fn.get_ptr_safe())
		fn = *fn.get_ptr_safe();
	if (fn.type != ValueType::FUNCTION && fn.type != ValueType::NATIVE_FUNCTION && fn.type != ValueType::OVERLOAD && fn.type != ValueType::CLASS) // `spawn C(x)`: the task makes the object
		throw TypeError("spawn needs a function, got " + std::string(typeName(fn.type)) + "()", l, c);
	auto rec = std::make_shared<TaskRec>();
	rec->id = s.nextId++;
	rec->name = std::string(thread ? "thread " : "task ") + std::to_string(++s.spawnSeq);
	g_concMergeUnwound = mergeUnwoundImpl; // set by the first task: the VM asks it whether there can be any
	if (thread) { rec->threadId = rec->id; rec->threadName = rec->name; } // FFI handles opened in this thread are pinned to it (ffi_call.cpp)
	else if (s.cur) { rec->threadId = s.cur->threadId; rec->threadName = s.cur->threadName; }
	rec->line = l;
	rec->basePrio = rec->effPrio = prio >= 0 ? prio : s.cur->basePrio; // a child starts at its parent's base level, not at a boosted one
	if (rec->basePrio != 1)
		s.prioUsed = true;
	rec->fn = fn.type == ValueType::FUNCTION ? transferFunction(fn, direct) : fn;
	for (size_t i = 1; i < a.size(); i++) {
		if (isKwPack(a[i])) { // `spawn f(%n = 1)`: the named argument travels with its value copied for the task; the function binds it by name
			if (fn.type != ValueType::FUNCTION && fn.type != ValueType::CLASS)
				throw UnknownArgumentError("a named argument can only be passed to a function written in y--", l, c);
			auto *po = static_cast<PairedObject *>(a[i].ref.get());
			std::vector<std::pair<Value, Value>> kv;
			kv.reserve(po->pairs.size());
			for (auto &e : po->pairs) kv.push_back({e.first, transferOut(e.second)});
			Value np = Value::Paired(kv);
			static_cast<PairedObject *>(np.ref.get())->pct = po->pct;
			rec->args.push_back(np);
			continue;
		}
		rec->args.push_back(transferOut(a[i]));
	}
	VM *vm = taskCtx().activeVMs.empty() ? nullptr : taskCtx().activeVMs.back();
	if (!vm)
		throw InternalError("spawn outside a running program", l, c);
	rec->globals = vm->homeGlobals ? vm->homeGlobals : vm->globals;
	rec->methodResolver = vm->methodResolver;
	rec->importResolver = vm->importResolver;
	rec->moduleDir = vm->moduleDir;
	rec->ownCtx.reset(new TaskCtx());
	rec->ctx = rec->ownCtx.get();
	rec->ctx->saved.runDepth = 500 - kTaskRunDepth;
	rec->ctx->saved.nestDepth = kTaskNestDepth;
	rec->ctx->saved.backedgeBudget = (int)s.budget;
	if (s.det)
		rec->ctx->seedRng((uint32_t)(s.seed * 0x9E3779B97F4A7C15ull >> 32) ^ (uint32_t)(rec->id * 2654435761u));
	rec->detached = detached;
	if (!detached) {
		auto &kids = s.cur->children;
		if (kids.size() >= 64 && (kids.size() & (kids.size() - 1)) == 0) // N10: a weak_ptr keeps the whole record's storage: drop the dead ones (amortised, at every doubling)
			kids.erase(std::remove_if(kids.begin(), kids.end(), [](const std::weak_ptr<TaskRec> &w) { return w.expired(); }), kids.end());
		kids.push_back(rec);
	}
	s.live[rec.get()] = rec;
	s.ctxs.push_back(rec->ctx);
	s.pushReady(rec.get());
	g_concActive = true;
	if (detached) {
		syncPoint();
		return Value::None();
	}
	Value h = makeInst(makeTaskHandle(rec, true, thread ? g_threadCls : nullptr));
	syncPoint();
	return h;
}

// ---------------------------------------------------------------- channels
WaiterP popLive(std::deque<WaiterP> &q) {
	while (!q.empty()) {
		WaiterP w = q.front();
		q.pop_front();
		if (w->dead || (w->sel && w->sel->done))
			continue;
		return w;
	}
	return nullptr;
}
bool hasLive(std::deque<WaiterP> &q) {
	while (!q.empty() && (q.front()->dead || (q.front()->sel && q.front()->sel->done)))
		q.pop_front();
	return !q.empty();
}
void fire(const WaiterP &w) {
	w->fired = true;
	if (w->sel) {
		w->sel->done = true;
		w->sel->chosen = w->idx;
	}
	makeReady(w->task, Wake::Woken);
}
void deliverToRecv(const WaiterP &w, const Value &v) {
	w->got = v;
	if (w->sel)
		w->sel->value = v;
	fire(w);
}
// a parked chanSend's value is moved out: the waiter record must not keep a second reference (the receiver's binding would then run __copy__ for a value nobody else holds)
Value takeSendValue(const WaiterP &w) { return w->needCopy ? transferOut(w->val) : std::move(w->val); }

enum class Try { Ok, Empty, Closed };
Try tryRecv(ChanRec &c, Value &out) {
	if (!c.buf.empty()) {
		out = std::move(c.buf.front());
		c.buf.pop_front();
		if (auto w = popLive(c.sq)) { // room for a parked sender
			c.buf.push_back(takeSendValue(w));
			fire(w);
		}
		return Try::Ok;
	}
	if (auto w = popLive(c.sq)) {
		out = takeSendValue(w);
		fire(w);
		return Try::Ok;
	}
	return c.closed ? Try::Closed : Try::Empty;
}
// a copy is made only when the value really goes (a select's unchosen send never consumes it)
Try trySend(ChanRec &c, const Value &orig, bool needCopy) {
	if (c.closed)
		return Try::Closed;
	if (hasLive(c.rq)) {
		Value v = needCopy ? transferOut(orig) : orig;
		if (auto w = popLive(c.rq)) {
			deliverToRecv(w, v);
			return Try::Ok;
		}
		c.buf.push_back(v);
		return Try::Ok;
	}
	if (c.buf.size() < c.cap) {
		c.buf.push_back(needCopy ? transferOut(orig) : orig);
		return Try::Ok;
	}
	return Try::Empty; // full
}
void removeWaiter(std::deque<WaiterP> &q, const WaiterP &w) {
	w->dead = true;
	q.erase(std::remove(q.begin(), q.end(), w), q.end());
}

std::string chanTimeoutText(const char *what, double secs) { return std::string(what) + " timed out after " + num(secs) + " seconds"; }

Value chanSend(ChanRec &c, const Value &v, bool hasTimeout, double timeout, int l, int cc) {
	checkCancel(l);
	syncPoint();
	Value copy = transferOut(v);
	if (c.closed)
		raise("ClosedError", "channel is closed", l, cc);
	Try r = trySend(c, copy, false);
	if (r == Try::Ok)
		return Value::None();
	auto w = std::make_shared<Waiter>();
	w->task = S().cur;
	w->isSend = true;
	w->val = std::move(copy);
	c.sq.push_back(w);
	S().cur->waiting = {w};
	Wake wk = park("Channel.send", l, hasTimeout ? timeout : -1);
	S().cur->waiting.clear();
	if (w->fired) {
		if (w->closedWake)
			raise("ClosedError", "channel is closed", l, cc);
		return Value::None();
	}
	removeWaiter(c.sq, w);
	throwWake(wk, chanTimeoutText("send", timeout), l, cc);
}
Value chanRecv(ChanRec &c, bool hasTimeout, double timeout, int l, int cc) {
	checkCancel(l);
	syncPoint();
	Value out;
	Try r = tryRecv(c, out);
	if (r == Try::Ok)
		return out;
	if (r == Try::Closed)
		raise("ClosedError", "channel is closed and empty", l, cc);
	auto w = std::make_shared<Waiter>();
	w->task = S().cur;
	c.rq.push_back(w);
	S().cur->waiting = {w};
	Wake wk = park("Channel.recv", l, hasTimeout ? timeout : -1);
	S().cur->waiting.clear();
	if (w->fired) {
		if (w->closedWake)
			raise("ClosedError", "channel is closed and empty", l, cc);
		return w->got;
	}
	removeWaiter(c.rq, w);
	throwWake(wk, chanTimeoutText("recv", timeout), l, cc);
}
void chanClose(ChanRec &c) {
	if (c.closed)
		return;
	c.closed = true;
	while (auto w = popLive(c.rq)) {
		w->closedWake = true;
		fire(w);
	}
	while (auto w = popLive(c.sq)) {
		w->closedWake = true;
		fire(w);
	}
}

// select: the generated code adds the cases in text order, then `wait()` picks one
int selectWait(SelRec &sr, int l, int cc) {
	Sched &s = S();
	checkCancel(l);
	syncPoint();
	std::vector<int> ready;
	for (size_t i = 0; i < sr.cases.size(); i++) {
		ChanRec &c = *sr.cases[i].ch;
		bool ok = sr.cases[i].isSend ? (c.closed || hasLive(c.rq) || c.buf.size() < c.cap) : (!c.buf.empty() || hasLive(c.sq) || c.closed);
		if (ok)
			ready.push_back((int)i);
	}
	if (!ready.empty()) {
		int pick = ready[s.det ? s.rng() % ready.size() : taskCtx().rng()() % ready.size()];
		SelCase &sc = sr.cases[pick];
		if (sc.isSend) {
			if (trySend(*sc.ch, sc.val, true) == Try::Closed)
				raise("ClosedError", "channel is closed", l, cc);
		} else {
			Value out;
			if (tryRecv(*sc.ch, out) == Try::Closed)
				raise("ClosedError", "channel is closed and empty", l, cc);
			sr.value = std::move(out);
		}
		return pick;
	}
	if (sr.hasElse)
		return -1;
	TaskRec *me = s.cur;
	// the shared "done" state lives in `sr` itself: the waiters point at it
	std::vector<WaiterP> ws;
	for (size_t i = 0; i < sr.cases.size(); i++) {
		auto w = std::make_shared<Waiter>();
		w->task = me;
		w->idx = (int)i;
		w->isSend = sr.cases[i].isSend;
		w->val = sr.cases[i].val;
		w->needCopy = true;
		w->sel = std::shared_ptr<SelRec>(std::shared_ptr<SelRec>(), &sr); // non-owning alias: sr outlives the wait
		(w->isSend ? sr.cases[i].ch->sq : sr.cases[i].ch->rq).push_back(w);
		ws.push_back(w);
	}
	sr.done = false;
	sr.chosen = -1;
	me->waiting = ws;
	Wake wk = park("select", l, sr.hasAfter ? (sr.after > 0 ? sr.after : 0) : -1); // a time that is already over: it fires at once
	me->waiting.clear();
	for (size_t i = 0; i < ws.size(); i++)
		removeWaiter(ws[i]->isSend ? sr.cases[i].ch->sq : sr.cases[i].ch->rq, ws[i]);
	if (sr.done && sr.chosen >= 0) {
		WaiterP w = ws[sr.chosen];
		if (w->closedWake)
			raise("ClosedError", w->isSend ? "channel is closed" : "channel is closed and empty", l, cc);
		return sr.chosen;
	}
	if (wk == Wake::Timeout && sr.hasAfter)
		return -1;
	throwWake(wk, "select timed out", l, cc);
}

// the lock changed hands (or was just let go): the releasing task loses what the waiters gave it, the new holder gets the boost of those still waiting
void prioAfterRelease(TaskRec *newHolder) {
	Sched &s = S();
	if (!s.prioUsed || !s.inited || !s.cur)
		return;
	if (s.cur->effPrio > s.cur->basePrio)
		prioRecompute(s.cur);
	if (newHolder && aliveTask(newHolder))
		prioRecompute(newHolder);
}

// ---------------------------------------------------------------- mutex
struct GuardRef : RefObject {
	std::shared_ptr<MutexRec> m;
	explicit GuardRef(std::shared_ptr<MutexRec> mm) : m(std::move(mm)) {}
	Value *get_ptr() override { return &m->value; }
	~GuardRef() override {
		MutexRec &mr = *m;
		mr.locked = false;
		mr.holder = nullptr;
		while (!mr.waitq.empty()) { // hand the lock straight to the first waiter (no barging)
			TaskRec *w = mr.waitq.front();
			mr.waitq.pop_front();
			if (w->st == TaskRec::Blocked) {
				mr.locked = true;
				mr.holder = w;
				makeReady(w, Wake::Woken);
				break;
			}
		}
		prioAfterRelease(mr.holder);
	}
};
Value mutexLock(const std::shared_ptr<MutexRec> &m, int l, int c) {
	Sched &s = S();
	TaskRec *me = s.cur;
	checkCancel(l);
	syncPoint();
	if (m->locked) {
		if (m->holder == me)
			raise("DeadlockError", "task '" + me->name + "' (line " + std::to_string(l) + ") locks a Mutex it already holds", l, c);
		if (m->holder) {
			std::string cyc = cycleMessage({m->holder}, true, l);
			if (!cyc.empty())
				raise("DeadlockError", cyc, l, c);
		}
		m->waitq.push_back(me);
		me->waitMtx = m.get();
		me->waitIsLock = true;
		Wake w = park("Mutex.lock", l);
		if (w != Wake::Woken) {
			auto &q = m->waitq;
			q.erase(std::remove(q.begin(), q.end(), me), q.end());
			if (m->holder == me) { // handed the lock and woken for another reason in the same turn: give it back
				m->locked = false;
				m->holder = nullptr;
			}
			throwWake(w, "lock timed out", l, c);
		}
	} else {
		m->locked = true;
		m->holder = me;
	}
	return Value::FromExisting(std::make_shared<GuardRef>(m), ValueType::REFERENCE);
}

// ---------------------------------------------------------------- rwlock
// grant the lock to the waiters at the front of the queue that can enter now: one writer, or every reader up to the next writer
void rwPump(RwRec &r) {
	while (!r.waitq.empty()) {
		RwRec::Waiter w = r.waitq.front();
		if (w.write) {
			if (r.writer || !r.readers.empty())
				break;
			r.writer = w.t;
			r.waitq.pop_front();
			makeReady(w.t, Wake::Woken);
			break;
		}
		if (r.writer)
			break;
		r.readers.push_back(w.t);
		r.waitq.pop_front();
		makeReady(w.t, Wake::Woken);
	}
}
void rwRelease(RwRec &r, TaskRec *owner, bool write) {
	if (write)
		r.writer = nullptr;
	else {
		auto it = std::find(r.readers.begin(), r.readers.end(), owner);
		if (it != r.readers.end())
			r.readers.erase(it);
	}
	rwPump(r);
	Sched &s = S();
	if (s.prioUsed && s.inited && s.cur) {
		if (s.cur->effPrio > s.cur->basePrio)
			prioRecompute(s.cur);
		std::vector<TaskRec *> now;
		if (r.writer)
			now.push_back(r.writer);
		else
			now = r.readers;
		for (TaskRec *h : now)
			if (aliveTask(h))
				prioRecompute(h);
	}
}
struct RwGuardRef : RefObject {
	std::shared_ptr<RwRec> r;
	TaskRec *owner;
	bool write;
	RwGuardRef(std::shared_ptr<RwRec> rr, TaskRec *o, bool w) : r(std::move(rr)), owner(o), write(w) {}
	Value *get_ptr() override { return write ? &r->value : &r->constView; }
	~RwGuardRef() override { rwRelease(*r, owner, write); }
};
Value rwAcquire(const std::shared_ptr<RwRec> &r, bool write, bool tryOnly, int l, int c) {
	Sched &s = S();
	TaskRec *me = s.cur;
	const char *what = write ? "RwLock.write" : "RwLock.read";
	if (!tryOnly) {
		checkCancel(l);
	}
	syncPoint();
	const bool holdsRead = std::find(r->readers.begin(), r->readers.end(), me) != r->readers.end();
	if (tryOnly && (r->writer == me || (write && holdsRead)))
		return Value::None(); // a try_ never raises: this task cannot get it
	if (r->writer == me)
		raise("DeadlockError", "task '" + me->name + "' (line " + std::to_string(l) + ") " + (write ? "writes" : "reads") + " a RwLock it already holds for writing", l, c);
	if (write && holdsRead)
		raise("DeadlockError", "task '" + me->name + "' (line " + std::to_string(l) + ") asks for write() of a RwLock it holds a read guard of: there is no upgrade (use write() from the start)", l, c);
	const bool free = write ? (!r->writer && r->readers.empty() && r->waitq.empty()) : (!r->writer && r->waitq.empty());
	if (free) {
		if (write)
			r->writer = me;
		else
			r->readers.push_back(me);
	} else {
		if (tryOnly)
			return Value::None();
		std::vector<TaskRec *> holders;
		if (r->writer)
			holders.push_back(r->writer);
		else
			holders = r->readers;
		std::string cyc = cycleMessage(holders, true, l);
		if (!cyc.empty())
			raise("DeadlockError", cyc, l, c);
		r->waitq.push_back({me, write});
		me->waitRw = r.get();
		me->waitIsLock = true;
		Wake w = park(what, l);
		if (w != Wake::Woken) {
			auto &q = r->waitq;
			bool queued = false;
			for (auto it = q.begin(); it != q.end(); ++it)
				if (it->t == me) {
					q.erase(it);
					queued = true;
					break;
				}
			if (queued)
				rwPump(*r); // a reader behind a cancelled writer may enter now
			else
				rwRelease(*r, me, write); // granted and woken for another reason in the same turn: give it back
			throwWake(w, "lock timed out", l, c);
		}
	}
	if (!write) {
		r->constView = r->value;
		r->constView.isConst = true;
	}
	return Value::FromExisting(std::make_shared<RwGuardRef>(r, me, write), ValueType::REFERENCE);
}

// ---------------------------------------------------------------- atomic
Value atomValue(const AtomicRec &a) {
	if (a.isBool)
		return Value::Bool(a.v != 0);
	if (a.kind)
		return fixedFromInt128(a.kind, a.v);
	return Value::Int((long long)a.v);
}
y_i128 atomArg(const AtomicRec &a, const Value &v, int l, int c) {
	Value x = v;
	while (x.type == ValueType::REFERENCE && x.get_ptr_safe())
		x = *x.get_ptr_safe();
	if (a.isBool) {
		if (x.type != ValueType::BOOL)
			throw TypeError("Atomic[bool] takes a bool", l, c);
		return x.bVal ? 1 : 0;
	}
	if (x.type == ValueType::FIXED) {
		if (fwIsFloat(fwKind(x)))
			throw TypeError("an Atomic holds integers, got " + std::string(fwName(fwKind(x))), l, c);
		return fixedInt(x);
	}
	if (x.type == ValueType::INT)
		return x.iVal;
	if (x.type == ValueType::BOOL)
		return x.bVal ? 1 : 0;
	throw TypeError("an Atomic holds integers, got " + std::string(typeName(x.type)) + "()", l, c);
}
bool atomFits(const AtomicRec &a, y_i128 v) {
	if (a.kind)
		return v >= fwMin(a.kind) && v <= fwMax(a.kind);
	return v >= (y_i128)INT64_MIN && v <= (y_i128)INT64_MAX;
}
y_i128 atomWrap(const AtomicRec &a, y_i128 v) {
	if (a.kind)
		return fixedInt(Value::Fixed(a.kind, fixedWrapBits(a.kind, v)));
	return (y_i128)(long long)(unsigned long long)v;
}

void pollTimers();
// ---------------------------------------------------------------- class setup
// the arguments of a method, in place (no copy: a value only the caller holds is told by its use count and moved, not copied)
struct ArgView {
	const std::vector<Value> *v;
	size_t off, n;
	const Value &operator[](size_t i) const { return (*v)[off + i]; }
	size_t size() const { return n; }
};
using Method = std::function<Value(SyncObject *, const ArgView &, int, int)>;
void addMethod(ClassObject *cls, const char *name, Method f) {
	cls->methods[name] = {Value::Native([f, name](const std::vector<Value> &a, int l, int c) -> Value {
									 SyncObject *so = a.empty() ? nullptr : asSync(a[0]);
									 if (!so)
										 throw TypeError(std::string(name) + "() needs the object it belongs to", l, c);
									 ArgView av{&a, a.size() > 2 ? 2 : a.size(), a.size() > 2 ? a.size() - 2 : 0};
									 return f(so, av, l, c);
								 }),
		AccessLevel::PUBLIC};
	g_classEpoch++;
}
// timeout: 1.5 (a keyword argument, last) -> seconds; `a` then holds the positional arguments only
bool takeTimeout(ArgView &a, double &secs, int l, int c) {
	if (a.n == 0 || !isKwPack(a[a.n - 1]))
		return false;
	auto *p = static_cast<PairedObject *>(a[a.n - 1].ref.get());
	for (auto &kv : p->pairs) {
		if (kv.first.type == ValueType::STRING && kv.first.asString() == "timeout") {
			Value t = kv.second;
			if (t.type == ValueType::INT)
				secs = (double)t.iVal;
			else if (t.type == ValueType::FLOAT)
				secs = t.fVal;
			else
				throw TypeError("timeout must be a number of seconds", l, c);
			if (!(secs >= 0)) // NaN too: it would break the order of the timers
				throw ValueError("timeout must not be negative", l, c);
			a.n--;
			return true;
		}
		throw UnknownArgumentError("unknown keyword argument '" + (kv.first.type == ValueType::STRING ? kv.first.asString() : std::string("?")) + "'", l, c);
	}
	return false;
}
template <class A> void needN(const A &a, size_t lo, size_t hi, const char *fn, int l, int c) {
	if (a.size() < lo)
		throw MissingArgumentError(std::string(fn) + "() needs " + std::to_string(lo) + " argument" + (lo == 1 ? "" : "s"), l, c);
	if (a.size() > hi)
		throw TooManyArgumentsError(std::string(fn) + "() takes at most " + std::to_string(hi) + " argument" + (hi == 1 ? "" : "s"), l, c);
}
double secondsOf(const Value &v, const char *fn, int l, int c) {
	if (v.type == ValueType::INT)
		return (double)v.iVal;
	if (v.type == ValueType::FLOAT)
		return v.fVal;
	throw TypeError(std::string(fn) + "() takes a number of seconds", l, c);
}

void setupClasses(Env &env) {
	auto mk = [&](const char *name) {
		Value cv = Value::Class(name);
		g_classVals.push_back(cv);
		return static_cast<ClassObject *>(cv.ref.get());
	};
	g_taskCls = mk("Task");
	g_chanCls = mk("Channel");
	g_mutexCls = mk("Mutex");
	g_rwCls = mk("RwLock");
	g_atomicCls = mk("Atomic");
	g_selCls = mk("__Select");
	g_threadCls = mk("Thread");
	g_threadVal = g_classVals.back();
	auto dsp = [](const char *kind) {
		return [kind](SyncObject *so, const ArgView &, int, int) -> Value {
			if (so->kind == SyncObject::TASK)
				return Value::String("<" + so->klass->name + " '" + so->task->name + "'>");
			return Value::String(std::string("<") + kind + ">");
		};
	};
	for (ClassObject *cls : {g_taskCls, g_threadCls, g_chanCls, g_mutexCls, g_rwCls, g_atomicCls}) {
		addMethod(cls, "__display__", dsp(cls->name.c_str()));
		addMethod(cls, "__inspect__", dsp(cls->name.c_str()));
	}
	// ---- Task and Thread (a Thread handle is a task handle of the class Thread)
	auto addBoth = [](const char *name, Method f) {
		addMethod(g_taskCls, name, f);
		addMethod(g_threadCls, name, f);
	};
	addBoth("join", [](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 0, 0, "join", l, c);
		return joinTask(so->task, l, c);
	});
	addBoth("done", [](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 0, 0, "done", l, c);
		return Value::Bool(so->task->st == TaskRec::Done);
	});
	addBoth("cancel", [](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 0, 0, "cancel", l, c);
		cancelTask(so->task.get());
		return Value::None();
	});
	addBoth("cancelled", [](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 0, 0, "cancelled", l, c);
		return Value::Bool(so->task->cancelReq);
	});
	addBoth("cancel_after", [](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 1, 1, "cancel_after", l, c);
		TaskRec *t = so->task.get();
		double secs = 0;
		if (a[0].type != ValueType::NONE) {
			secs = secondsOf(a[0], "cancel_after", l, c);
			if (secs != secs || secs < 0)
				throw ValueError("cancel_after() takes a number of seconds that is not negative (0 or None clears the deadline)", l, c);
		}
		Sched &s = S();
		if (t->hasDl) {
			s.dls.erase(t->dlIt);
			t->hasDl = false;
		}
		if (secs > 0 && t->st != TaskRec::Done) {
			t->dlSecs = secs;
			t->dlIt = s.dls.emplace(std::make_pair(nowSecs() + secs, s.timerSeq++), t);
			t->hasDl = true;
		}
		return Value::None();
	});
	addBoth("timed_out", [](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 0, 0, "timed_out", l, c);
		return Value::Bool(so->task->deadlineHit);
	});
	// ---- Channel
	addMethod(g_chanCls, "send", [](SyncObject *so, const ArgView &a0, int l, int c) -> Value {
		ArgView a = a0;
		double t = 0;
		bool ht = takeTimeout(a, t, l, c);
		needN(a, 1, 1, "send", l, c);
		Value tmp;
		return chanSend(*so->chan, fitElem(*so->chan, a[0], tmp, l, c), ht, t, l, c);
	});
	addMethod(g_chanCls, "recv", [](SyncObject *so, const ArgView &a0, int l, int c) -> Value {
		ArgView a = a0;
		double t = 0;
		bool ht = takeTimeout(a, t, l, c);
		needN(a, 0, 0, "recv", l, c);
		return chanRecv(*so->chan, ht, t, l, c);
	});
	addMethod(g_chanCls, "try_send", [](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 1, 1, "try_send", l, c);
		checkCancel(l);
		syncPoint();
		if (so->chan->closed)
			raise("ClosedError", "channel is closed", l, c);
		Value tmp;
		return Value::Bool(trySend(*so->chan, fitElem(*so->chan, a[0], tmp, l, c), true) == Try::Ok);
	});
	addMethod(g_chanCls, "try_recv", [](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 0, 0, "try_recv", l, c);
		checkCancel(l);
		syncPoint();
		Value out;
		Try r = tryRecv(*so->chan, out);
		if (r == Try::Closed)
			raise("ClosedError", "channel is closed and empty", l, c);
		if (r == Try::Empty)
			throw EmptyContainerError("channel is empty", l, c);
		return out;
	});
	addMethod(g_chanCls, "close", [](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 0, 0, "close", l, c);
		syncPoint();
		chanClose(*so->chan);
		return Value::None();
	});
	addMethod(g_chanCls, "is_closed", [](SyncObject *so, const ArgView &, int, int) -> Value { return Value::Bool(so->chan->closed); });
	addMethod(g_chanCls, "len", [](SyncObject *so, const ArgView &, int, int) -> Value { return Value::Int((long long)so->chan->buf.size()); });
	addMethod(g_chanCls, "capacity", [](SyncObject *so, const ArgView &, int, int) -> Value { return Value::Int((long long)so->chan->cap); });
	// `for v in ch do:` drives __advance__(step); a closed and empty channel ends the loop
	g_chanCls->methods["__traverse__"] = {Value::Native([](const std::vector<Value> &a, int, int) -> Value { return a[0]; }), AccessLevel::PUBLIC}; // the channel is its own iterator
	addMethod(g_chanCls, "__advance__", [](SyncObject *so, const ArgView &, int l, int c) -> Value {
		try {
			return chanRecv(*so->chan, false, 0, l, c);
		} catch (LangError &e) {
			if (e.type == "ClosedError")
				throw IteratorError("channel is closed and empty", l, c);
			throw;
		}
	});
	// ---- Mutex
	addMethod(g_mutexCls, "lock", [](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 0, 0, "lock", l, c);
		return mutexLock(so->mtx, l, c);
	});
	addMethod(g_mutexCls, "try_lock", [](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 0, 0, "try_lock", l, c);
		syncPoint();
		if (so->mtx->locked)
			return Value::None();
		return mutexLock(so->mtx, l, c);
	});
	// ---- Task.each / map / fold (static: the receiver slot is None, the arguments start at index 2)
	auto statics = [](const char *name, size_t lo, size_t hi, std::function<Value(const ArgView &, int, int)> f) {
		g_taskCls->methods[name] = {Value::Native([=](const std::vector<Value> &a, int l, int c) -> Value {
										 ArgView av{&a, a.size() > 2 ? 2 : a.size(), a.size() > 2 ? a.size() - 2 : 0};
										 needN(av, lo, hi, (std::string("Task.") + name).c_str(), l, c);
										 ensureInit();
										 return f(av, l, c);
									 }),
			AccessLevel::PUBLIC};
		g_classEpoch++;
	};
	g_threadCls->methods["start"] = {Value::Native([](const std::vector<Value> &a, int l, int c) -> Value { // Thread.start(f, args...)
									 ensureInit();
									 if (a.size() < 3)
										 throw MissingArgumentError("Thread.start needs a function", l, c);
									 return spawnImpl(std::vector<Value>(a.begin() + 2, a.end()), l, c, false, -1, true);
								 }),
		AccessLevel::PUBLIC};
	g_classEpoch++;
	statics("each", 2, 2, [](const ArgView &a, int l, int c) -> Value {
		Value fn = eachFunction(a[1], "each", l, c);
		std::vector<Value> items = eachItems(a[0], "each", l, c);
		for (auto &e : items) {
			eachStep(l);
			callFn(fn, {e}, l, c);
		}
		return Value::None();
	});
	statics("map", 2, 2, [](const ArgView &a, int l, int c) -> Value {
		Value fn = eachFunction(a[1], "map", l, c);
		std::vector<Value> items = eachItems(a[0], "map", l, c);
		std::vector<Value> out;
		out.reserve(items.size());
		for (auto &e : items) {
			eachStep(l);
			out.push_back(transferOut(callFn(fn, {e}, l, c)));
		}
		return Value::List(out);
	});
	statics("fold", 4, 4, [](const ArgView &a, int l, int c) -> Value {
		Value fn = eachFunction(a[2], "fold", l, c);
		eachFunction(a[3], "fold", l, c); // the combine function: checked, but with one worker there is nothing to combine
		std::vector<Value> items = eachItems(a[0], "fold", l, c);
		Value acc = transferOut(a[1]);
		for (auto &e : items) {
			eachStep(l);
			acc = transferOut(callFn(fn, {acc, e}, l, c));
		}
		return acc;
	});
	// ---- RwLock
	addMethod(g_rwCls, "read", [](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 0, 0, "read", l, c);
		return rwAcquire(so->rw, false, false, l, c);
	});
	addMethod(g_rwCls, "write", [](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 0, 0, "write", l, c);
		return rwAcquire(so->rw, true, false, l, c);
	});
	addMethod(g_rwCls, "try_read", [](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 0, 0, "try_read", l, c);
		return rwAcquire(so->rw, false, true, l, c);
	});
	addMethod(g_rwCls, "try_write", [](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 0, 0, "try_write", l, c);
		return rwAcquire(so->rw, true, true, l, c);
	});
	// ---- Atomic
	auto atom = [](SyncObject *so) -> AtomicRec & { return *so->atom; };
	addMethod(g_atomicCls, "load", [atom](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 0, 0, "load", l, c);
		syncPoint();
		return atomValue(atom(so));
	});
	addMethod(g_atomicCls, "store", [atom](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 1, 1, "store", l, c);
		syncPoint();
		AtomicRec &r = atom(so);
		y_i128 v = atomArg(r, a[0], l, c);
		if (!atomFits(r, v))
			throw OverflowError("value " + std::to_string((long long)v) + " does not fit " + (r.kind ? std::string(fwName(r.kind)) : "int"), l, c);
		r.v = v;
		return Value::None();
	});
	addMethod(g_atomicCls, "exchange", [atom](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 1, 1, "exchange", l, c);
		syncPoint();
		AtomicRec &r = atom(so);
		y_i128 v = atomArg(r, a[0], l, c);
		if (!atomFits(r, v))
			throw OverflowError("value does not fit " + (r.kind ? std::string(fwName(r.kind)) : "int"), l, c);
		Value old = atomValue(r);
		r.v = v;
		return old;
	});
	addMethod(g_atomicCls, "compare_exchange", [atom](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 2, 2, "compare_exchange", l, c);
		syncPoint();
		AtomicRec &r = atom(so);
		y_i128 expect = atomArg(r, a[0], l, c), want = atomArg(r, a[1], l, c);
		if (r.v != expect)
			return Value::Bool(false);
		if (!atomFits(r, want))
			throw OverflowError("value does not fit " + (r.kind ? std::string(fwName(r.kind)) : "int"), l, c);
		r.v = want;
		return Value::Bool(true);
	});
	auto arith = [atom](const char *name, int sign, bool wrap, bool fetch) {
		return [=](SyncObject *so, const ArgView &a, int l, int c) -> Value {
			needN(a, 1, 1, name, l, c);
			syncPoint();
			AtomicRec &r = atom(so);
			if (r.isBool)
				throw TypeError(std::string("Atomic[bool] has no ") + name + "()", l, c);
			y_i128 d = atomArg(r, a[0], l, c);
			y_i128 res = sign > 0 ? r.v + d : r.v - d;
			Value old = atomValue(r);
			if (!atomFits(r, res)) {
				if (!wrap)
					throw OverflowError(std::string("Atomic ") + name + ": the result does not fit " + (r.kind ? std::string(fwName(r.kind)) : "int") + " (use wrapping_" + (sign > 0 ? "add" : "sub") + " to wrap)", l, c);
				res = atomWrap(r, res);
			}
			r.v = res;
			return fetch ? old : atomValue(r);
		};
	};
	addMethod(g_atomicCls, "add", arith("add", 1, false, false));
	addMethod(g_atomicCls, "sub", arith("sub", -1, false, false));
	addMethod(g_atomicCls, "wrapping_add", arith("wrapping_add", 1, true, false));
	addMethod(g_atomicCls, "wrapping_sub", arith("wrapping_sub", -1, true, false));
	addMethod(g_atomicCls, "fetch_add", arith("fetch_add", 1, false, true));
	addMethod(g_atomicCls, "fetch_sub", arith("fetch_sub", -1, false, true));
	// ---- select (the parser turns `select: {...}` into these calls)
	addMethod(g_selCls, "recv", [](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 1, 1, "select recv", l, c);
		SyncObject *ch = asSync(a[0]);
		if (!ch || ch->kind != SyncObject::CHANNEL)
			throw TypeError("a select case needs a Channel, got " + std::string(typeName(a[0].type)) + "()", l, c);
		so->sel->cases.push_back({false, ch->chan, a[0], Value::None()});
		return Value::None();
	});
	addMethod(g_selCls, "send", [](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 2, 2, "select send", l, c);
		SyncObject *ch = asSync(a[0]);
		if (!ch || ch->kind != SyncObject::CHANNEL)
			throw TypeError("a select case needs a Channel, got " + std::string(typeName(a[0].type)) + "()", l, c);
		Value tmp;
		so->sel->cases.push_back({true, ch->chan, a[0], fitElem(*ch->chan, a[1], tmp, l, c)});
		return Value::None();
	});
	addMethod(g_selCls, "wait", [](SyncObject *so, const ArgView &a, int l, int c) -> Value {
		needN(a, 0, 0, "select", l, c);
		return Value::Int(selectWait(*so->sel, l, c));
	});
	addMethod(g_selCls, "value", [](SyncObject *so, const ArgView &, int, int) -> Value { return so->sel->value; });
	for (auto &cv : g_classVals)
		(void)cv;
	env.set("Task", g_classVals[0], true);
	env.set("Thread", g_threadVal, true);
}

std::shared_ptr<SyncObject> newSync(ClassObject *cls, SyncObject::Kind k) { return std::make_shared<SyncObject>(cls, k); }

// the element type text the parser put in front of the arguments (`Channel[int](4)`), or ""
std::string takeTypeMarker(std::vector<Value> &a) {
	if (!a.empty() && a[0].type == ValueType::STRING) {
		const std::string &s = a[0].asString();
		if (s.size() > 3 && s[0] == '\x01' && s[1] == 'T' && s[2] == ':') {
			std::string t = s.substr(3);
			if (t.size() > 2 && t.compare(t.size() - 2, 2, "()") == 0)
				t.resize(t.size() - 2);
			a.erase(a.begin());
			return t;
		}
	}
	return "";
}

void markValues(VM &vm, std::vector<Value> &vs) {
	for (auto &v : vs)
		vm.markValue(v);
}
void markWaiters(VM &vm, std::deque<WaiterP> &q) {
	for (auto &w : q) {
		vm.markValue(w->val);
		vm.markValue(w->got);
	}
}
void markRoots(VM &vm) {
	for (auto &cv : g_classVals)
		vm.markValue(cv);
	if (!S().inited)
		return;
	for (auto &kv : S().live) {
		TaskRec &t = *kv.first;
		vm.markValue(t.fn);
		markValues(vm, t.args);
		vm.markValue(t.result);
		markValues(vm, t.pinned);
		for (auto &w : t.waiting) {
			vm.markValue(w->val);
			vm.markValue(w->got);
		}
		if (t.globals)
			vm.markEnv(t.globals.get());
	}
}
void markInstance(VM &vm, InstanceObject *inst) {
	auto *so = dynamic_cast<SyncObject *>(inst);
	if (!so)
		return;
	if (so->task) {
		vm.markValue(so->task->fn);
		markValues(vm, so->task->args);
		vm.markValue(so->task->result);
		markValues(vm, so->task->pinned);
	}
	if (so->chan) {
		for (auto &v : so->chan->buf)
			vm.markValue(const_cast<Value &>(v));
		markWaiters(vm, so->chan->rq);
		markWaiters(vm, so->chan->sq);
	}
	if (so->mtx)
		vm.markValue(so->mtx->value);
	if (so->rw) {
		vm.markValue(so->rw->value);
		vm.markValue(so->rw->constView);
	}
	if (so->sel) {
		vm.markValue(so->sel->value);
		for (auto &c : so->sel->cases) {
			vm.markValue(c.chVal);
			vm.markValue(c.val);
		}
	}
}
bool gcSafe() {
	Sched &s = S();
	if (s.dtorBlocked > 0)
		return false;
	for (TaskCtx *c : s.ctxs)
		if (c->activeVMs.size() != 1)
			return false;
	return true;
}
} // namespace

namespace {
// real clock only: timers whose time has come make their tasks ready (the virtual clock moves only when every task is blocked)
void pollTimers() {
	Sched &s = S();
	if (s.det || nextDue() < 0)
		return;
	fireDue(nowSecs());
}
} // namespace

// N10: the native runtime copies a VM value (bytes, a vector, a Path, a library object) across a task boundary with the VM's own rules (src/strict_rt.cpp xfer_v)
Value concTransferOut(const Value &v) { return transferOut(v); }
void concShield(bool on) {
	if (!S().inited)
		return;
	if (on)
		shieldOn();
	else
		shieldOff();
}
void concPreempt(bool call) {
	Sched &s = S();
	if (call && g_hot.backedgeBudget < 0) { // shieldOff: a cancellation waits for the next loop turn
		g_hot.backedgeBudget = 0;
		return;
	}
	g_hot.backedgeBudget = (int)s.budget;
	if (!s.inited)
		return;
	pollTimers();
	checkCancel(0);
	if (!s.anyReady())
		return;
	TaskRec *t = s.cur;
	t->st = TaskRec::Ready;
	s.pushReady(t);
	runNext();
}

void concSetDeterministic(unsigned long long seed) {
	Sched &s = S();
	s.det = true;
	s.seed = seed;
	s.rng.seed(seed);
	taskCtx().seedRng((uint32_t)seed);
}
int concTaskStack(const char *at) {
	const TaskRec *t = S().cur;
	const uintptr_t a = (uintptr_t)at;
	if (!t || !t->co.top || a > t->co.top || t->co.top - a >= kCStack) return -1;
	return t->co.top - a > kCStack - (160u << 10); // the rest is for the error itself and for C++ code called at the deepest point
}
void concSetTaskStack(size_t bytes) { S().taskSlots = std::max<size_t>(256, bytes / sizeof(Value)); }
void concSetCleanupGrace(double secs) { S().grace = secs; }
void concSetTaskBudget(long n) { S().budget = std::max<long>(1, n); }

void concFinishMain() {
	Sched &s = S();
	if (!s.inited)
		return;
	// every task still alive is joined (the main body ended; no task outlives the program); the first failure is raised
	std::vector<TaskP> alive;
	for (auto &kv : s.live)
		if (kv.first != s.mainRec.get()) {
			if (kv.first->detached)
				cancelTask(kv.first); // detached tasks do not outlive the program: CancelledError, their finally runs
			alive.push_back(kv.second);
		}
	std::sort(alive.begin(), alive.end(), [](const TaskP &a, const TaskP &b) { return a->id < b->id; });
	std::vector<std::pair<int, LangError>> errs;
	for (auto &t : alive) {
		JoinGuard g(s.dtorBlocked);
		while (t->st != TaskRec::Done) {
			Wake w = waitDone(t.get(), 0, true);
			if (w == Wake::Deadlock) {
				errs.emplace_back(t->id, makeError("DeadlockError", s.cur->wakeMsg, 0, 0));
				break;
			}
		}
		if (t->failed && !t->taken) {
			t->taken = true;
			errs.emplace_back(t->id, *t->err);
		}
	}
	if (!errs.empty()) {
		s.cur->scopeErrs = std::move(errs);
		raisePendingImpl();
	}
}

void registerConcurrency(Env &env) {
	if (!g_taskCls)
		setupClasses(env);
	else {
		env.set("Task", g_classVals[0], true);
		env.set("Thread", g_threadVal, true);
	}
	g_concMarkRoots = markRoots;
	g_concMarkInstance = markInstance;
	g_concGcSafe = gcSafe;
	g_concRaisePending = raisePendingImpl;
	g_concDestructor = destructorImpl;
	transferHook = transferHookImpl;
	env.set("__spawn", Value::Native([](const std::vector<Value> &a, int l, int c) { return spawnImpl(a, l, c, false); }), false);
	env.set("__spawn_block", Value::Native([](const std::vector<Value> &a, int l, int c) { return spawnImpl(a, l, c, true); }), false); // `spawn<<caps>>: {...}`: the closure was written right here
	env.set("__thread_block", Value::Native([](const std::vector<Value> &a, int l, int c) { return spawnImpl(a, l, c, true, -1, true); }), false); // `Thread.start<<caps>>: {...}`
	env.set("__task_result", Value::Native([](const std::vector<Value> &a, int, int) { // (in a generic function only the function that was started tells a `-> None`)
		TaskRec *t = static_cast<SyncObject *>(a[0].ref.get())->task.get();
		t->hasResult = t->fn.type != ValueType::FUNCTION || static_cast<FunctionObject *>(t->fn.ref.get())->returnType != ValueType::NONE;
		return a[0];
	}), false);
	env.set("__spawn_detached", Value::Native([](const std::vector<Value> &a, int l, int c) { return spawnImpl(a, l, c, false, -1, false, true); }), false);
	env.set("__spawn_block_detached", Value::Native([](const std::vector<Value> &a, int l, int c) { return spawnImpl(a, l, c, true, -1, false, true); }), false);
	static const auto prioOf = [](const std::vector<Value> &a, int l, int c) { // the compiler passes 0, 1 or 2; source code that names the helper or a damaged .ymc can pass anything, and the number indexes the run queues
		if (a.empty() || a[0].type != ValueType::INT || a[0].iVal < 0 || a[0].iVal > 2)
			throw ValueError("a task priority is 0 (low), 1 (normal) or 2 (high)", l, c);
		return (int)a[0].iVal;
	};
	env.set("__spawn_at", Value::Native([](const std::vector<Value> &a, int l, int c) { int p = prioOf(a, l, c); return spawnImpl(std::vector<Value>(a.begin() + 1, a.end()), l, c, false, p); }), false);
	env.set("__spawn_block_at", Value::Native([](const std::vector<Value> &a, int l, int c) { int p = prioOf(a, l, c); return spawnImpl(std::vector<Value>(a.begin() + 1, a.end()), l, c, true, p); }), false);
	env.set("yield", Value::Native([](const std::vector<Value> &a, int l, int c) -> Value {
		needN(a, 0, 0, "yield", l, c);
		ensureInit();
		checkCancel(l);
		Sched &s = S();
		pollTimers();
		if (s.anyReady()) {
			TaskRec *t = s.cur;
			t->st = TaskRec::Ready;
			s.pushReady(t);
			runNext();
		}
		return Value::None();
	}),
		false);
	env.set("sleep", Value::Native([](const std::vector<Value> &a, int l, int c) -> Value {
		needN(a, 1, 1, "sleep", l, c);
		double secs = secondsOf(a[0], "sleep", l, c);
		if (!(secs >= 0))
			throw ValueError("sleep() takes a number of seconds that is not negative", l, c);
		ensureInit();
		checkCancel(l);
		Wake w = park("sleep", l, secs);
		if (w != Wake::Timeout)
			throwWake(w, "", l, c);
		return Value::None();
	}),
		false);
	env.set("current_task", Value::Native([](const std::vector<Value> &a, int l, int c) -> Value {
		needN(a, 0, 0, "current_task", l, c);
		ensureInit();
		Sched &s = S();
		return makeInst(makeTaskHandle(s.live[s.cur], false));
	}),
		false);
	env.set("__shield_end", Value::Native([](const std::vector<Value> &, int, int) -> Value { // the end of a finally block in a program without `spawn` (OP_SHIELD_END in the others)
		concShield(false);
		return Value::None();
	}),
		false);
	env.set("Channel", Value::Native([](const std::vector<Value> &a0, int l, int c) -> Value {
		ensureInit();
		std::vector<Value> a = a0;
		std::string elem = takeTypeMarker(a);
		needN(a, 0, 1, "Channel", l, c);
		long long cap = 0;
		if (!a.empty()) {
			if (a[0].type != ValueType::INT || a[0].iVal < 0)
				throw ValueError("a Channel capacity is a whole number, 0 or more", l, c);
			cap = a[0].iVal;
		}
		auto o = newSync(g_chanCls, SyncObject::CHANNEL);
		o->chan = std::make_shared<ChanRec>();
		o->chan->cap = (size_t)cap;
		o->chan->elem = elem;
		o->chan->espec = elemSpec(elem, l, c);
		return makeInst(o);
	}),
		false);
	env.set("Mutex", Value::Native([](const std::vector<Value> &a0, int l, int c) -> Value {
		ensureInit();
		std::vector<Value> a = a0;
		takeTypeMarker(a);
		needN(a, 1, 1, "Mutex", l, c);
		auto o = newSync(g_mutexCls, SyncObject::MUTEX);
		o->mtx = std::make_shared<MutexRec>();
		o->mtx->value = transferOut(a[0]);
		return makeInst(o);
	}),
		false);
	env.set("RwLock", Value::Native([](const std::vector<Value> &a0, int l, int c) -> Value {
		ensureInit();
		std::vector<Value> a = a0;
		takeTypeMarker(a);
		needN(a, 1, 1, "RwLock", l, c);
		auto o = newSync(g_rwCls, SyncObject::RWLOCK);
		o->rw = std::make_shared<RwRec>();
		o->rw->value = transferOut(a[0]);
		return makeInst(o);
	}),
		false);
	env.set("Atomic", Value::Native([](const std::vector<Value> &a0, int l, int c) -> Value {
		ensureInit();
		std::vector<Value> a = a0;
		std::string elem = takeTypeMarker(a);
		needN(a, 1, 1, "Atomic", l, c);
		auto o = newSync(g_atomicCls, SyncObject::ATOMIC);
		o->atom = std::make_shared<AtomicRec>();
		AtomicRec &r = *o->atom;
		if (elem == "bool")
			r.isBool = true;
		else if (!elem.empty() && elem != "int") {
			r.kind = fwFromName(elem);
			if (!r.kind || fwIsFloat(r.kind))
				throw TypeError("Atomic[" + elem + "]: an Atomic holds bool, int or a fixed-width integer (int8 ... uint64)", l, c);
		}
		y_i128 v = atomArg(r, a[0], l, c);
		if (!atomFits(r, v))
			throw OverflowError("value does not fit " + (r.kind ? std::string(fwName(r.kind)) : "int"), l, c);
		r.v = v;
		return makeInst(o);
	}),
		false);
	env.set("__select_new", Value::Native([](const std::vector<Value> &a, int l, int c) -> Value {
		ensureInit();
		needN(a, 2, 2, "select", l, c);
		auto o = newSync(g_selCls, SyncObject::SELECT);
		o->sel = std::make_shared<SelRec>();
		o->sel->hasElse = a[0].type == ValueType::BOOL && a[0].bVal;
		if (a[1].type != ValueType::NONE) {
			o->sel->hasAfter = true;
			o->sel->after = secondsOf(a[1], "select after", l, c);
		}
		return makeInst(o);
	}),
		false);
}

// ---- I/O that yields (docs/concurrency.md "I/O"): the caller is about to do a blocking read or write on `fd`; when other tasks exist this one
// parks until the descriptor is ready, so they keep running. The blocking call itself then returns at once. Without a second task and in
// --deterministic mode this returns immediately (the call just blocks, as before). On Windows concWaitFd always does: the descriptors of the core are no sockets.
ConcNativeHooks g_concNative{nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
void concTurnDue() {
	if (g_concNative.turn_due) g_concNative.turn_due();
	else if (g_concActive && !S().det && g_hot.backedgeBudget > 1) g_hot.backedgeBudget = 1; // (not under --deterministic: there only the seed decides)
}
void concBridgeLock() { if (g_concNative.bridge_lock) g_concNative.bridge_lock(); }
void concBridgeUnlock() { if (g_concNative.bridge_unlock) g_concNative.bridge_unlock(); }
void concSpawn(std::function<void()> body) {
	if (g_concNative.spawn) {
		g_concNative.spawn(std::move(body));
		return;
	}
	// the VM: a detached task whose function is a native one that runs the body (an error of it is reported by the task)
	Value fn = Value::Native([body = std::move(body)](const std::vector<Value> &, int, int) -> Value {
		body();
		return Value::None();
	});
	spawnImpl({fn}, 0, 0, false, -1, false, true);
}
void concWaitFd(int fd, bool forWrite, int line, int col) {
#ifndef _WIN32
	if (g_concNative.can_yield && g_concNative.can_yield()) {
		g_concNative.wait_fd(fd, forWrite, -1, line, col);
		return;
	}
	if (!g_concActive)
		return;
	Sched &s = S();
	if (!s.inited || !s.cur || s.det || s.live.size() < 2)
		return;
	pollfd p = ioPollfd(fd, forWrite);
	if (sysPoll(&p, 1, 0) != 0)
		return; // ready now (or an error: the real call reports it)
	TaskRec *me = s.cur;
	s.io.push_back({me, fd, forWrite});
	me->ioWait = true;
	Wake w = park(forWrite ? "a write" : "a read", line);
	if (w != Wake::Woken)
		throwWake(w, "", line, col);
#else
	(void)fd; (void)forWrite; (void)line; (void)col;
#endif
}
// true when concWaitFd / concWaitFdFor would really park the calling task: inside a task, with another task alive, not under --deterministic
bool concCanYield() {
	if (g_concNative.can_yield && g_concNative.can_yield())
		return true;
	if (!g_concActive)
		return false;
	Sched &s = S();
	return s.inited && s.cur && !s.det && s.live.size() >= 2;
}
// the library hook (docs/library-abi.md "Waiting for a descriptor"): park this task until `fd` is ready or `timeout` seconds pass (< 0: no limit).
// 1 ready (or in error: the real call reports it), 0 the time ran out, -1 not handled (see concCanYield): the library waits by itself, as before.
// A cancellation or a deadline of the task is raised from here (CancelledError / DeadlineError), a program-wide deadlock as DeadlockError.
int concWaitFdFor(int fd, bool forWrite, double timeout, int line, int col) {
#ifdef _WIN32
	if (fd < 0) // WSAPoll reports an invalid socket as ready at once: the library waits by itself
		return -1;
#endif
	if (!concCanYield())
		return -1;
	if (g_concNative.can_yield && g_concNative.can_yield())
		return g_concNative.wait_fd(fd, forWrite, timeout, line, col);
	checkCancel(line);
	pollfd p = ioPollfd(fd, forWrite);
	if (sysPoll(&p, 1, 0) != 0)
		return 1;
	if (timeout == 0)
		return 0;
	Sched &s = S();
	TaskRec *me = s.cur;
	s.io.push_back({me, fd, forWrite});
	me->ioWait = true;
	Wake w = park(forWrite ? "a write" : "a read", line, timeout);
	if (w == Wake::Timeout)
		return 0;
	if (w != Wake::Woken)
		throwWake(w, "", line, col);
	return 1;
}
// ---- blocking file operations on helper threads (docs/concurrency.md "Concurrency 1.5"): up to 4 threads, started when a job finds none idle, never joined (they sleep on the queue until the process ends)
#ifndef _WIN32
namespace {
struct OffJob {
	std::function<void()> fn;
	std::exception_ptr err;
	std::mutex m;
	std::condition_variable cv;
	bool done = false;
	int rd = -1, wr = -1;
};
struct OffPool {
	std::mutex m;
	std::condition_variable cv;
	std::deque<std::shared_ptr<OffJob>> q;
	int threads = 0, idle = 0;
};
OffPool &offPool() {
	static OffPool *p = new OffPool; // leaked on purpose: the helper threads outlive static destruction
	return *p;
}
void offWorker() {
	OffPool &P = offPool();
	for (;;) {
		std::shared_ptr<OffJob> j;
		{
			std::unique_lock<std::mutex> lk(P.m);
			P.idle++;
			P.cv.wait(lk, [&] { return !P.q.empty(); });
			P.idle--;
			j = P.q.front();
			P.q.pop_front();
		}
		try {
			j->fn();
		} catch (...) {
			j->err = std::current_exception();
		}
		char b = 'x'; // the byte first: once `done` is set the caller may close the pipe (and the descriptor numbers are reused)
		ssize_t r = ::write(j->wr, &b, 1);
		(void)r;
		{
			std::lock_guard<std::mutex> lk(j->m);
			j->done = true;
			j->cv.notify_all(); // under the lock: the caller that sees `done` (it takes the same lock) may destroy the job at once
		}
	}
}
} // namespace
#endif
void concOffload(const std::function<void()> &fn, int line, int col) {
#ifndef _WIN32
	if (!concCanYield()) {
		fn();
		return;
	}
	int fds[2];
	if (::pipe(fds) != 0) {
		fn();
		return;
	}
	auto j = std::make_shared<OffJob>();
	j->fn = fn;
	j->rd = fds[0];
	j->wr = fds[1];
	{
		OffPool &P = offPool();
		std::lock_guard<std::mutex> lk(P.m);
		P.q.push_back(j);
		if (P.idle < (int)P.q.size() && P.threads < 4) {
			P.threads++;
			std::thread(offWorker).detach();
		}
		P.cv.notify_one();
	}
	auto finish = [&] {
		std::unique_lock<std::mutex> lk(j->m);
		j->cv.wait(lk, [&] { return j->done; });
	};
	try {
		for (;;) {
			{
				std::lock_guard<std::mutex> lk(j->m);
				if (j->done)
					break;
			}
			if (concWaitFdFor(j->rd, false, -1, line, col) < 0)
				break;
		}
	} catch (...) {
		finish(); // the helper still uses the caller's data: wait for it, then raise the cancel
		::close(fds[0]);
		::close(fds[1]);
		throw;
	}
	finish();
	::close(fds[0]);
	::close(fds[1]);
	if (j->err)
		std::rethrow_exception(j->err);
#else
	(void)line; (void)col;
	fn();
#endif
}
void concFileWait(FileObject *f, int line, int col) {
#ifndef _WIN32
	if (!f->busy.load() || !concCanYield())
		return;
	static int idle[2] = {-1, -1}; // a descriptor that is never ready: waiting on it with a timeout is a task sleep that works in the VM and in native tasks
	if (idle[0] < 0 && ::pipe(idle) != 0)
		idle[0] = idle[1] = -1;
	while (f->busy.load()) {
		if (idle[0] < 0 || concWaitFdFor(idle[0], false, 0.001, line, col) < 0)
			break;
	}
#else
	(void)f; (void)line; (void)col;
#endif
}
// Do the next `n` bytes of the file (or all that is left of it, at most 1 MiB) lie in the page cache? Then a read does not wait for the disk, and the trip to a helper
// thread would cost more than the read. They are copied into one small buffer that nobody looks at; the stream does not notice
static bool inPageCache(FileObject *f, long long n) {
#if defined(__linux__) && defined(__GLIBCXX__) && defined(RWF_NOWAIT)
	struct Fb : std::filebuf {
		static int fd(std::filebuf &b) { return (b.*(&Fb::_M_file)).fd(); }
	};
	const int fd = Fb::fd(*f->stream.rdbuf());
	struct stat st;
	if (fd < 0 || ::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size == 0) // (a file below /proc says 0)
		return false;
	const long long at = ::lseek(fd, 0, SEEK_CUR), want = std::min<long long>(n, (long long)st.st_size - at);
	if (at < 0 || want > (1 << 20))
		return false;
	if (want <= 0)
		return true;
	constexpr long long kPart = 1 << 16;
	static thread_local std::unique_ptr<char[]> sink(new char[kPart]);
	iovec io[16];
	int k = 0;
	for (long long left = want; left > 0; left -= kPart)
		io[k++] = {sink.get(), (size_t)std::min(left, kPart)};
	return ::preadv2(fd, io, k, at, RWF_NOWAIT) == want;
#else
	(void)f; (void)n;
	return false;
#endif
}
void concFileOp(FileObject *f, const std::function<void()> &fn, int line, int col, bool worth, long long reads) {
#ifndef _WIN32
	if (!concCanYield()) {
		fn();
		return;
	}
	concFileWait(f, line, col);
	bool exp = false;
	if (!f->busy.compare_exchange_strong(exp, true)) { // (not reached with one worker) cannot wait: run it here
		fn();
		return;
	}
	struct Free {
		FileObject *f;
		~Free() { f->busy.store(false); }
	} fr{f};
	if (!worth) {
		fn();
		return;
	}
	if (reads > 0) {
		bool done = false;
		const auto now = [&] { if ((done = inPageCache(f, reads))) fn(); };
		if (g_concNative.unbridged)
			g_concNative.unbridged(now);
		else
			now();
		if (done)
			return;
	}
	concOffload(fn, line, col);
#else
	(void)line; (void)col; (void)worth; (void)reads;
	fn();
#endif
}
// bytes of stdin already read into the C library's buffer (a line the descriptor will not announce again); 0 when unknown
bool concStdinBuffered() {
#if defined(__GLIBC__)
	return stdin->_IO_read_end > stdin->_IO_read_ptr;
#else
	return false;
#endif
}
// a y-- function called from a native library function (Regex.replace_with): runs in a nested VM like Task.each does
Value callFunctionFromNative(const Value &fn, const std::vector<Value> &args, int l, int c) { return callFn(fn, args, l, c); }

// the Thread.start thread the running task belongs to (0, "main" when none): where an FFI handle opened now is pinned (src/ffi_call.cpp)
int concThreadId() {
	if (!g_concActive) return 0;
	Sched &s = S();
	return s.cur ? s.cur->threadId : 0;
}
std::string concThreadName() {
	if (!g_concActive) return "main";
	Sched &s = S();
	return s.cur && s.cur->threadId ? s.cur->threadName : "main";
}
