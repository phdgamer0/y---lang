#pragma once
#ifndef YLANG_CONC_HPP
#define YLANG_CONC_HPP
// Concurrency in the VM (docs/concurrency.md): tasks on ONE worker thread, each on its own coroutine stack with its own VM value stack.
// Everything lives in src/conc.cpp; this header is what the rest of the interpreter needs.
#include "objects.hpp"
#include <string>

struct Env;
// registers spawn/yield/sleep/current_task and Task, Channel, Mutex, Atomic in the built-in environment (Interpreter::registerBuiltins)
void registerConcurrency(Env &env);
// run flags (src/yrun.cpp)
void concSetDeterministic(unsigned long long seed); // --deterministic=SEED: seeded scheduling choices and a virtual clock
void concSetTaskStack(size_t bytes);                 // --task-stack=BYTES: the value stack of a task (default 64 KB)
void concSetCleanupGrace(double seconds);             // --cleanup-grace=S: how long cleanup of a cancelled task may block (default 5)
void concSetTaskBudget(long loopTurns);              // --task-budget=N: loop back-edges a task may run before others get a turn (default 10000)
// the end of the program: waits for every task still alive (errors of tasks nobody joined are raised)
void concFinishMain();
// true once any task other than main exists (the VM's hot loop ticks its budget only then)
extern bool g_concActive;
// the loop budget of the running task is used up (a loop turn or a call counted it down to zero): refill it, let timers fire, and give
// the worker to another ready task; also where a cancelled task gets its CancelledError in a loop that never blocks
void concPreempt();
// a blocking read or write on `fd` is next: park this task until the descriptor is ready when other tasks exist (POSIX poll; no-op elsewhere)
void concWaitFd(int fd, bool forWrite, int line, int col);
// libraries (Socket): wait for a descriptor with a deadline, yielding to other tasks. 1 ready, 0 timed out (timeout in seconds, < 0 none), -1 not handled:
// the caller is not in a task, no other task is alive, or the platform has no waiting list (Windows, --deterministic): wait by yourself
int concWaitFdFor(int fd, bool forWrite, double timeout, int line, int col);
bool concCanYield(); // true when concWaitFdFor would park the task
bool concStdinBuffered(); // stdin has bytes in the C buffer: a read will not block
// the `Thread.start` thread the running task belongs to (its own task or one it spawned): id 0 / name "main" when none. An FFI handle opened in a thread is pinned to it.
int concThreadId();
std::string concThreadName();
#endif
