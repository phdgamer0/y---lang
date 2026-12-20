// Which native task backend a platform gets (docs/concurrency.md, "Native tasks"). Included first by the task runtime and by the strict emitter.
//   YS_NATIVE_TASKS   native tasks exist here (the emitter compiles spawn / Channel / ... instead of refusing it as VM-only)
//   YS_CTX_UCONTEXT   context switch through <ucontext.h> (macOS; also forced on Linux with -DYS_CTX_UCONTEXT to test it); else a hand-written switch:
//                     src/ctx_switch_x86_64.S (Linux x86-64) or src/ctx_switch_aarch64.S (Linux arm64)
//   YS_IO_POLL        waits for a file descriptor and the timers go through poll(2) (macOS); else epoll + timerfd (Linux; -DYS_IO_POLL forces poll)
// Windows (fibers) is not here yet: the VM runs concurrency there.
#pragma once
#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
#define YS_NATIVE_TASKS 1
#elif defined(__APPLE__)
#define YS_NATIVE_TASKS 1
#ifndef YS_CTX_UCONTEXT
#define YS_CTX_UCONTEXT 1
#endif
#ifndef YS_IO_POLL
#define YS_IO_POLL 1
#endif
#endif
