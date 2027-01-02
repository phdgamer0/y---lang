#pragma once
#ifndef YLANG_CONC_HPP
#define YLANG_CONC_HPP
// Concurrency in the VM (docs/concurrency.md): tasks on ONE worker thread, each on its own coroutine stack with its own VM value stack.
// Everything lives in src/conc.cpp; this header is what the rest of the interpreter needs.
#include "objects.hpp"
#include <functional>
#include <string>

struct Env;
// registers spawn/yield/sleep/current_task and Task, Channel, Mutex, Atomic in the built-in environment (Interpreter::registerBuiltins)
void registerConcurrency(Env &env);
// run flags (src/yrun.cpp)
void concSetDeterministic(unsigned long long seed); // --deterministic=SEED: seeded scheduling choices and a virtual clock
void concSetTaskStack(size_t bytes);                 // --task-stack=BYTES: the value stack of a task (default 64 KB)
void concSetCleanupGrace(double seconds);             // --cleanup-grace=S: how long cleanup of a cancelled task may block (default 5)
void concSetTaskBudget(long loopTurns);              // --task-budget=N: loop back-edges a task may run before others get a turn (default 10000)
#ifndef YLANG_HOST_TABLE // not for libraries (a library gets no table entry for these: a compile error, not a link error)
// a value leaves a task as the VM copies it (TransferError for what cannot cross); used by the native runtime for the values it holds as VM objects
Value concTransferOut(const Value &v);
#endif
// the end of the program: waits for every task still alive (errors of tasks nobody joined are raised)
void concFinishMain();
// true once any task other than main exists (the VM's hot loop ticks its budget only then)
extern bool g_concActive;
#ifndef YLANG_HOST_TABLE
// the loop budget of the running task is used up (a loop turn or a call counted it down to zero): refill it, let timers fire, and give
// the worker to another ready task; also where a cancelled task gets its CancelledError in a loop that never blocks
void concShield(bool on); // a finally block or a handler of a cancellation starts / is over
void concPreempt(bool call);
// a call that held the whole thread (Time.Sleep, a wait for a process) is over: the running task gives its turn away at its next loop turn, not only when its loop budget is used up
void concTurnDue();
#endif
// a blocking read or write on `fd` is next: park this task until the descriptor is ready when other tasks exist (POSIX poll; no-op elsewhere)
void concWaitFd(int fd, bool forWrite, int line, int col);
// libraries (Socket): wait for a descriptor with a deadline, yielding to other tasks. 1 ready, 0 timed out (timeout in seconds, < 0 none), -1 not handled:
// the caller is not in a task, no other task is alive, or the platform has no waiting list (Windows, --deterministic): wait by yourself
int concWaitFdFor(int fd, bool forWrite, double timeout, int line, int col);
bool concCanYield(); // true when concWaitFdFor would park the task
int concTaskStack(const char *at); // a native function called in a task (a handler of Http): 1 the C stack of the task is nearly used up at address `at`, 0 there is room, -1 `at` is not on it
// run `fn` (it must touch no VM value: plain C++ data only, and may throw) on a helper thread while the calling task parks, so other tasks keep running (regular files: epoll cannot
// wait on them). Outside a task, with nothing else alive, under --deterministic and on Windows `fn` just runs here. An exception of `fn` is rethrown in the caller. A cancel that arrives
// while it runs is raised when the operation has ended (the helper may still hold the caller's buffers).
void concOffload(const std::function<void()> &fn, int line, int col);
#ifndef YLANG_HOST_TABLE
// concOffload for one file handle's operation on its stream: a second task that wants the same stream waits (polling every millisecond) until the first one is done
// every other use of the stream (tell, seek, size, a loop over the lines...) calls this first: it waits while another task's operation is on the stream
void concFileWait(FileObject *f, int line, int col);
// `worth` false: the operation is known to be short (a small write into the stream buffer, a line already buffered): it runs here, after the wait for the stream, without the helper's cost (about 20 us)
void concFileOp(FileObject *f, const std::function<void()> &fn, int line, int col, bool worth = true, long long reads = 0); // reads: fn reads up to that many bytes, which needs no helper thread when they lie in the page cache
#endif
// native programs (src/strict_task_rt.cpp) register how a native task waits; the VM's own tasks do not use this
#include "conc_hook.hpp"
// N11 (D210): libraries that serve many clients (Http.Server). Both work in the VM and in a native program with several workers.
// concSpawn: start a detached task whose body is C++ (a failure of the body is printed; a task still alive when main ends is cancelled: concWaitFdFor then raises CancelledError, so the body ends).
// In a native program the body runs on any worker WITHOUT the bridge lock: parsing, socket I/O and TLS run in parallel on all workers.
// ConcBridgeGuard: hold the bridge lock while the body makes, reads or frees VM values (Value, InstanceObject, ...) or calls a y-- function value through the library's Caller; a no-op in the VM
// (one worker) and when nesting. Never hold it across a wait: concWaitFdFor gives it back by itself, but a plain blocking call would stall every library call.
void concSpawn(std::function<void()> body);
void concBridgeLock();
void concBridgeUnlock();
struct ConcBridgeGuard {
	ConcBridgeGuard() { concBridgeLock(); }
	~ConcBridgeGuard() { concBridgeUnlock(); }
	ConcBridgeGuard(const ConcBridgeGuard &) = delete;
	ConcBridgeGuard &operator=(const ConcBridgeGuard &) = delete;
};
bool concStdinBuffered(); // stdin has bytes in the C buffer: a read will not block
// the `Thread.start` thread the running task belongs to (its own task or one it spawned): id 0 / name "main" when none. An FFI handle opened in a thread is pinned to it.
int concThreadId();
std::string concThreadName();
#ifdef YLANG_HOST_TABLE
inline int concWaitFdFor(int fd, bool forWrite, double timeout, int l, int c) { return ylangHost().concWaitFdFor(fd, forWrite, timeout, l, c); }
inline bool concCanYield() { return ylangHost().concCanYield(); }
inline void concOffload(const std::function<void()> &fn, int l, int c) { ylangHost().concOffload(fn, l, c); }
inline void concSpawn(std::function<void()> body) { ylangHost().concSpawn(body); }
inline void concBridgeLock() { ylangHost().concBridgeLock(); }
inline void concBridgeUnlock() { ylangHost().concBridgeUnlock(); }
inline void concWaitFd(int fd, bool forWrite, int l, int c) { ylangHost().concWaitFd(fd, forWrite, l, c); }
inline int concTaskStack(const char *at) { return ylangHost().concTaskStack(at); }
inline bool concStdinBuffered() { return ylangHost().concStdinBuffered(); }
inline int concThreadId() { return ylangHost().concThreadId(); }
inline std::string concThreadName() { std::string s; ylangHost().concThreadName(s); return s; }
#endif
#endif
