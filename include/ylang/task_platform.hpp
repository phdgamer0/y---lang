// Which native task backend a platform gets (docs/concurrency.md, "Native tasks"). Included first by the task runtime and by the strict emitter.
//   YS_NATIVE_TASKS   native tasks exist here (the emitter compiles spawn / Channel / ... instead of refusing it as VM-only)
//   YS_CTX_UCONTEXT   context switch through <ucontext.h> (macOS; also forced on Linux with -DYS_CTX_UCONTEXT to test it); else a hand-written switch:
//                     src/ctx_switch_x86_64.S (Linux x86-64) or src/ctx_switch_aarch64.S (Linux arm64)
//   YS_IO_POLL        waits for a file descriptor and the timers go through poll(2) (macOS); else epoll + timerfd (Linux; -DYS_IO_POLL forces poll)
//   YS_CTX_FIBER      Windows (MinGW g++): Win32 fibers for the tasks, WSAPoll for descriptor waits, a loopback socket pair for the worker nudge, a vectored exception
//                     handler for stack overflow. Compiled in only with -DYS_WIN_FIBERS (cmake -DYLANG_WIN_FIBERS=ON; the Windows CI job does): untested until CI is green.
//                     Without it Windows has no native tasks and `ymm -t` refuses spawn / Channel / ... as VM-only; the VM runs concurrency there.
#pragma once
#if defined(YLANG_NO_NATIVE_TASKS) // left out of the build: cmake -DYLANG_WITH_NATIVE_TASKS=OFF (docs/build-flags.md); the VM runs concurrency
#elif defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
#define YS_NATIVE_TASKS 1
#elif defined(__APPLE__)
#define YS_NATIVE_TASKS 1
#ifndef YS_CTX_UCONTEXT
#define YS_CTX_UCONTEXT 1
#endif
#ifndef YS_IO_POLL
#define YS_IO_POLL 1
#endif
#elif defined(_WIN32) && defined(YS_WIN_FIBERS) && defined(__GNUC__) && !defined(_MSC_VER)
#define YS_NATIVE_TASKS 1
#define YS_CTX_FIBER 1
#ifndef YS_IO_POLL
#define YS_IO_POLL 1
#endif
#endif
