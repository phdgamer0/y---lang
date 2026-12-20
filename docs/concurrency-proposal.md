# Concurrency proposal: what to build first, and what to ask the owner

Status: owner answered on 2026-12-20 (section 8, "Decided 2026-12-20"). Phases 0 and 1 are done (section 9); phase 2 (VM tasks on one worker, 1.0 feature set) is done and described in `docs/concurrency.md` and section 10. Where sections 1-7 still say "proposal" or "recommended", section 8 wins.

This is the decision document. The long semantic design already exists and has many owner answers: `docs/concurrency-design.md` (sections 1-13; called "the design" below) and the first research note `docs/ymm_concurrency_findings.md`. Prototype numbers: branch `proto/taskswitch`, `proto/taskswitch/README.md`. This document does three things the design does not: it compares the model families side by side, it cuts the design down to a smallest first version with a clear order of work, and it collects what is still undecided as self-contained questions (section 5). Where it says "design section N" it refers to `docs/concurrency-design.md`. Where it disagrees with the design it says so (section 6).

## 1. Goals and non-goals

Users should be able to:

1. **Run CPU work in parallel.** Split a job over the cores and collect the results (`spawn` several tasks, `join`; later `Task.map`).
2. **Wait without blocking the program.** Timers, sockets, files, `input()`: one task waits, others run. No `async`/`await`, no coloured functions (owner, design section 8).
3. **Run background tasks.** A logger, a prefetcher, a worker fed by a queue, with a defined lifetime and defined error handling.
4. **Get the same behaviour in the VM and in native builds**, and reproduce a failing interleaving in a test.

Non-goals for version 1:

- Shared mutable memory between tasks with user-written locking around plain lists or objects. Sharing is frozen values and a few sync types only.
- Preemptive forced kill of a task. Cancellation is cooperative (design 10.7).
- `async`/`await`, futures as values, stackless compilation of arbitrary functions.
- Distributed or multi-process concurrency, actors with supervision trees, STM.
- A parallel garbage collector. The VM keeps its cycle collector; it runs per task (design 12.2, 13.1).
- Any claim about speed against Go or Tokio. Gates and numbers only (design 10.5).
- Memory-model tuning for users: sequentially consistent atomics only (design 3.3).

## 2. Survey of models that fit y--

Facts about this codebase that decide most of the comparison (verified in the source on this branch unless marked):

- **Collections share elements.** `[t]` shares `t`, `[$t]` copies (owner rule). So `let xs = [a, b]` followed by handing `xs` to another thread hands over `a` and `b` too. "Pass the list to a worker" is not a private copy unless a deep copy is made. This is the fact that kills unrestricted shared memory.
- **VM values.** `Value` holds `std::shared_ptr<HeapObject>` (`include/ylang/objects.hpp:55`, `isConst` at :41). Counts are `shared_ptr` control blocks. Every heap object also sits in one process-wide intrusive list `gc_head` (`objects.hpp:143`, walked by the cycle collector in `src/vm_ops.cpp:163,421`). References (`@x`) are `(weak_ptr<StackLife>, slot index, generation)` (`objects.hpp:732`), not raw pointers; the value stack never moves (`include/ylang/vm.hpp:49`).
- **VM hidden state.** `static thread_local` recursion guards and caches in `src/vm.cpp:40,339`, `src/vm_ops.cpp:20-22,282-283,321`, `src/objects.cpp:31,947,965,1145,1192,1433`, `include/ylang/objects.hpp:220-221,1352`; plain globals `g_warnLine/g_warnCol` (`src/vm_ops.cpp:1456`), `g_pendingWarning` (`vm.hpp:14`), `g_cloneDunders`, `g_shareInstances` (`src/objects.cpp:26-27`); lazy caches in code objects (`Chunk::globalCache`, `Chunk::attrCache`, function call caches, design 13 header); `static std::mt19937` generators (`src/methods.cpp:1372,1385,1879`, `include/ylang/lib_typed.hpp:93`).
- **Native strict.** `ys::sp` is `std::__shared_ptr<T, _S_single>`: non-atomic counts on purpose (`include/ylang/strict_rt.hpp:41-44`); `Obj::rc` is a plain 64-bit integer (`strict_rt.hpp:69`). `main` runs on a 1 GB `makecontext` stack in the main thread (report.md, S11 entry). Runtime helpers use `thread_local` (`strict_rt.hpp:145,1631,1660,1724`).
- **Language.** Generics v1 (`docs/generics.md`) make `Channel[T]` writable; native monomorphises (`Channel_int`). Generics have no constraints, so a user generic cannot say "T must be sendable". `Channel[T]` would be a built-in generic type like `list[T]`, checked by the compiler. The project is C++17.

### 2.1 OS threads with shared memory and locks

```
let counter = Mutex(0)                       ~ lock around plain data
let t = Thread.start(work, $big_list)        ~ explicit copy
```

- **Semantics.** Threads see the same heap. Locks protect data by convention.
- **Sharing rules.** Poor fit. `[t]` shares inner objects, so a private copy needs `$` deep copies everywhere; one forgotten `$` is a race, and in dynamic mode nothing stops it. A `Mutex[T]` helps only if every path to the `T` goes through the guard, which holds only when `T` is never aliased from outside.
- **VM memory.** Not thread-safe today: `gc_head` list, chunk caches, `thread_local` guards that assume one task per OS thread, plain globals. Every object would need a lock or the interpreter a global lock (a GIL).
- **Cost of atomic counts.** See 2.7. VM counts are already atomic (measured below), so the count is not the blocker; the object contents and the intrusive list are.
- **Strict checker.** Cannot prove race freedom without an aliasing analysis the language does not have.
- **Native.** `std::thread` works in C++17 (`std::jthread` and stop tokens are C++20; we write our own stop flag, which design 3.4 wants anyway). Native counts are non-atomic and would all have to become atomic.
- **Verdict.** Keep only as `Thread.start` for thread-affine FFI and blocking work, with the same transfer rules as tasks. Not the main model.

### 2.2 Green threads / tasks on one OS thread (cooperative, run until block)

```
let a = spawn fib(30)
let b = spawn fib(31)
println(a.join() + b.join())
```

- **Semantics.** Many tasks, one worker. A task runs until it blocks (channel, lock, join, sleep, I/O) or its loop back-edge budget runs out. No parallel speed-up, but waiting overlaps, and a race on plain data is impossible between two tasks because only one runs at a time (interleaving races at sync points remain).
- **Sharing rules.** Could ignore them, but should not: if the rules are enforced from day one (copy or move across a task boundary), the later switch to many workers changes no program.
- **VM memory.** Nearly free: tasks are data (value stack, frames, instruction pointer). The work is splitting per-task state out of globals (section 4). Counts stay as they are.
- **Checker.** Same checks as the isolated model (2.4); they are what make the later parallel step safe.
- **Native.** Stackful tasks on pooled stacks with an assembly switch. Measured in `proto/taskswitch`: 8 ns per switch (16 ns round trip), 37 ns for a scheduler yield pair, 4.1 KB resident per blocked task (100k tasks 411 MB, 1M tasks 4.1 GB), 17.8 M short tasks/s on one core with the simple scheduler, 6.5 M/s with the multi-worker scheduler on one worker. `ucontext` is 19x slower per switch and is rejected.
- **Verdict.** This is phase A of the recommendation: it delivers goals 2, 3 and 4 and fixes every semantic rule, with the smallest runtime.

### 2.3 Actors and message passing (channels)

```
let jobs = Channel[int](64)
let out = Channel[int](64)
spawn<<@jobs, @out>>: { for n in jobs do: { out.send(n * n) } }
```

- **Semantics.** Tasks own their data and talk through channels. A bounded channel gives back-pressure.
- **Sharing rules.** The natural fit: a sent value is deep-copied, moved when the compiler can prove last use, or shared when frozen (`let const`). The deep copy keeps aliasing inside the sent graph (memo), so `[a, a]` arrives as `[a', a']`. Cost is O(size of message) per send, which is the price of "collections share elements".
- **VM memory.** A channel is a locked queue that owns the buffered graph (design 13.1 "domains"). The sender's graph is relinked or copied, so no object is reachable from two tasks.
- **Checker.** Strict can check the element type statically for most `T`. It cannot see inside a `function[...]` value (a lambda that captured `@n` has the same static type as one that did not): function values stay a dynamic check, see Q6.
- **Native.** A synchronised queue plus the task park/wake of the runtime. `Channel_int` after monomorphisation.
- **Verdict.** The core of v1.

### 2.4 Isolated tasks with frozen sharing (the design's model: R1-R3)

This is 2.2 + 2.3 plus the rule that makes parallelism sound: the only objects reachable from two tasks are frozen graphs (`let const`, read only, counted atomically) and sync objects (`Channel`, `Task`, later `Mutex`, `Atomic`). `@` references never cross. Sections 10.0 and 12.2 of the design give the rules (R1-R3, B1-B9) and the `TransferError` cases. Checker: a capture list at `spawn` is compile-time visible, so strict gives exact errors; dynamic mode runs one transfer walk at the crossing. This is the model recommended here. It is Rust's `Send`/`Sync` and Pony's `iso`/`val`/`tag` with no new type vocabulary: the existing sigils are the contract.

### 2.5 Async/await

```
async function fetch(url): { ... }
let page = await fetch(u)
```

Rejected by the owner (design 3.5): it colours every function that can reach a wait. The design records why a state-machine transform cannot be bounded in a language with function values (10.2). C++20 coroutines are 8x faster to switch and 70x smaller per task in the prototype (56 B versus 4.1 KB), but need C++20 and the colouring transform; they remain a later optimisation for leaf tasks that strict can prove (design 10.2), behind the same task interface.

### 2.6 Structured concurrency (task groups, nurseries)

Tasks cannot outlive the scope that started them; the scope joins them; an error in one cancels the others; errors are collected. It is not a competing model; it is the lifetime rule of 2.4. y-- gets it from an existing rule: the task handle is an object, objects are destroyed at scope exit, destruction joins (ruling 2026-12-14). No `nursery` block is needed. An opt-in `spawn_group(on_failure: cancel)` is already agreed (design section 10 owner answers).

### 2.7 Atomic refcounts: what they cost here

- **VM, measured now.** Microbenchmark in `/tmp` (not committed): copy and destroy of one handle, `-O2`, g++ 16, glibc 2.44, one pinned core, load average about 4.6, so noisy:

  | policy | ns per copy+destroy |
  |---|---|
  | `std::shared_ptr` (what `Value` uses) | 4.8 |
  | `__shared_ptr<_S_atomic>` | 4.6-4.8 |
  | `__shared_ptr<_S_single>` (what native strict uses) | 2.3-2.7 |

  The plain `shared_ptr` equals the atomic policy in a program with no threads and no `-pthread`: with glibc 2.34 and later libstdc++ always takes the atomic path. The design (12.2, "VM specifics") assumed the VM's counts turn atomic only when a second thread exists, and built a "10% gate" and a "single worker by default" decision on it. If that holds on the owner's toolchains, the VM already pays for atomic counts, a multi-worker VM adds nothing to count cost, and that gate loses its reason. **Corrected 2026-12-20 (section 9.3): measured on the real VM binary, this does not hold.** The `ymm` process is single-threaded, libstdc++ takes the non-atomic path through `__libc_single_threaded`, and the counts turn atomic (15-42% slower on object-heavy benchmarks) as soon as any thread exists. The microbenchmark above had a thread.
- **Native, measured earlier.** Switching to the single-thread policy cut instructions of `object_tree` from 219 to 142 Mi and `linked_list` from 714 to 606 Mi (report.md, S11 entry): atomic counts would cost 15-55% more instructions on pointer-heavy programs. That is why the design keeps non-atomic counts for task-local objects and a `shared` header bit for the few shared ones (design 12.2 B6, native gate 1%).
- **Contended counts** (several cores incrementing one hot object) cost 10-100x the uncontended price from cache-line bouncing. Not measured; the isolation model avoids it by construction because only frozen and sync objects can be reached from two tasks.
- **A GIL instead** (one lock around the VM, many OS threads): simplest for the VM, no parallel speed-up, and does nothing for native. Not recommended; it would be thrown away when the isolated model needs real parallelism.

### 2.8 Summary

| model | goal 1 parallel CPU | goal 2 wait | goal 3 background | race freedom provable | VM effort | native effort | fits `[t]` sharing |
|---|---|---|---|---|---|---|---|
| OS threads + locks | yes | blocks a thread | yes | no | high (lock everything) | medium | no |
| tasks, one worker | no | yes | yes | trivial at one worker | medium | medium | needs copies anyway |
| actors / channels | with workers | yes | yes | yes (by copy) | medium | medium | yes, by deep copy |
| isolated tasks + frozen (R1-R3) | with workers | yes | yes | yes, strict at compile time, dynamic at crossing | medium + phase B high | medium + phase B high | yes |
| async/await | with workers | yes | yes | needs `Send`-like rules | high (transform) | high (C++20) | n/a |
| structured scopes | (lifetime rule) | | | | free from scope exit | | |

## 3. Recommended version 1

### 3.1 Shape: one semantics, two delivery steps

**Phase A (version 1.0): isolated tasks on one worker.** Tasks, `Channel[T]`, `Task` handles, join at scope exit, cancellation, errors, deadlock detection, `--deterministic=SEED`, timers and blocking I/O that suspends only the calling task. The full transfer rules (copy, move, freeze, `TransferError`) are enforced from the first day, in strict at compile time and in dynamic mode at the crossing. One worker thread runs all tasks.

**Phase B (version 1.1): many workers.** Work stealing, the `shared` header bit with atomic counts for frozen and sync objects, per-worker chunk caches, `Mutex[T]`, `RwLock[T]`, `Atomic[T]`, `Task.each/map/fold`, `Thread.start`. Native first, VM second and only if the gates pass.

Why this cut. Real value comes first from semantics and from waiting/background work (goals 2-4), which need no atomics and no data-race reasoning. Parallel CPU work (goal 1) is the risky part, and the isolation rules make it a runtime switch afterwards: a program correct under one worker is race free under N workers, so phase B adds speed, not new rules. Each phase can ship alone. The prototype shows the switch is cheap enough for phase A on native (8 ns per switch) without any scheduler tuning; the multi-worker scheduler is not yet shown to scale (4.2 M/s on 12 workers versus 6.5 M/s on one, untuned and on a loaded machine, prototype README), so no all-core claim belongs in version 1.0.

[Decided 2026-12-20: `Mutex[T]` and `Atomic[T]` are in 1.0, section 8; only `RwLock` stays 1.1.] Mutex/RwLock/Atomic are in phase B, not A: with isolated tasks and channels, shared state can live in one owner task that others message, and at one worker a lock has nothing to protect against. Adding them later cannot break a 1.0 program. This differs from the design's stage 2, which lists them for the single-worker runtime (they are "trivially race-free with one worker"); the proposal defers them to keep 1.0 small (Q2).

### 3.2 Syntax (all forms already agreed in design sections 3 and 8; shown as v1.0 surface)

```
define function fib(n: int) -> int: {
   if n < 2: { return n }
   return fib(n - 1) + fib(n - 2)
}

define function main(): {
   ~ function form: arguments follow the capture rules ($x copy, plain = copy or move)
   let a = spawn fib(30)
   let b = spawn fib(31)
   println(a.join() + b.join())

   ~ block form with a capture list
   let const config = load_config()          ~ frozen: shared, never copied
   let results = Channel[int](64)
   let data = [1, 2, 3]
   spawn<<@const config, @results, data>>: {
      results.send(length(data) + config.port)
   }
   println(results.recv())
}                                            ~ tasks not yet joined are joined here
```

Capture table (design 3.1, owner-approved): `x` and `$x` copy or move; `@const x` shares a frozen value; `@x` only for sync types (`Channel`, `Task` in 1.0); any other `@x` is `TransferError` (compile error in strict). A channel loop: `for v in ch do: { ... }` ends when the channel is closed and empty. Methods: `send(v)`, `recv()`, `close()`, `try_send`, `recv(timeout: s)`. `Task`: `join()`, `cancel()`, `done()`, `detach()`, `cancel_after(s)`. Library: `yield()`, `sleep(s)`.

`println` from several tasks: each `println` call writes its whole line (text plus newline) with one `write` under a per-stream lock, so lines never split in the middle, in VM and native, at any worker count. The order of lines from different tasks is the scheduling order. In phase A it is fully determined by the program and the back-edge budget (same input, same output). With several workers it is not determined; tests must not depend on it. `stdout` and `stderr` are separate streams with no cross-order promise. `print` (no newline) is the same one-write rule per call, so two tasks printing `"a"` and `"b"` can interleave between calls but never inside one.

### 3.3 Errors

Existing classes are unchanged. New ones, all decided in the design (names and places in `include/ylang/errors.hpp`/`src/errors.cpp` are to be added):

| class | parent | when |
|---|---|---|
| `TransferError` | `RuntimeError` | a value cannot cross a task boundary (holds an `@` reference, a closure with `@` captures, a `__destruct__` class in a shared graph, a cycle in a shared graph) |
| `CancelledError` | new root beside `Error` | the task was cancelled; `catch Error` does not catch it; sticky (design 10.7, owner) |
| `AggregateError` | `Error` | scope exit with one or more failed or cancelled tasks; `e.errors` in spawn order (design 12.6, owner) |
| `TaskFailedError` | `Error` | a task's own error cannot cross (fields hold a reference or a hooked object) |
| `DeadlockError` | `RuntimeError` | provable cycle or quiescence only (design 10.4) |
| `ClosedError` | `RuntimeError` | `send` on a closed channel, `recv` on closed and empty |
| `TimeoutError` | `RuntimeError` | `recv(timeout: ...)`, `join(timeout: ...)` |

### 3.4 Exceptions, cancellation, deadlock, determinism

- **Error in a task.** The task ends. `join()` re-raises that task's own error unwrapped. A scope that exits holding unjoined tasks waits for them all and raises one `AggregateError` (entries in spawn order, so output is deterministic). A detached task's failure is printed to stderr and the exit code is unchanged (`--detached-errors=print|exit|ignore`, owner).
- **Cancellation.** `t.cancel()` sets a sticky flag. The task gets `CancelledError` at its next suspension point or loop back-edge. `finally` and destructors run in a shield with a 5 s budget (design 12.3). A scope that exits by error cancels its running children first, then joins them. No forced kill.
- **Deadlock.** Only the two provable cases of design 10.4: a lock/join cycle with known holders (phase B for locks; join cycles in A) and quiescence (all tasks blocked, no timer, I/O, thread or callback source). Everything else is a hang by definition; `ymm --dump-tasks` and `--diagnose-waits=S` help find it.
- **Determinism in tests.** `ymm --deterministic=SEED`: one worker, every sync operation is a scheduling point with a seeded switch probability, virtual clock, same seed gives the same output (design 12.1 states exactly what it does and does not promise). In phase A the default one-worker run is already deterministic, so the existing `tests/*.ymm` + `.expected` pattern works: the test runner runs concurrency tests with `--deterministic=0`, and a second pass with several seeds checks that results that do not depend on order (sums, sorted output, collected by `join`) are equal. Programs whose expected text depends on `println` order from several tasks are written to run under one fixed seed only.

### 3.5 What version 1.0 deliberately leaves out

Priorities and priority inheritance, `select`, `RwLock`, `Mutex`, `Atomic`, `Task.each/map/fold`, `Thread.start`, the blocking pool, multi-worker VM, stackless leaf tasks, record/replay. All are specified in the design; none is needed to deliver goals 2-4, and every one can be added without changing a 1.0 program. The owner has already accepted several of these into "version 1" (design section 8: `Thread.start`, priorities); the proposal asks to move them one step later (Q2).

## 4. Implementation plan

Estimates are agent-sessions of focused work (a session is roughly one day of the pace seen so far), risk H/M/L. Order follows the design's stages (10.9) with the proposal's cut.

| phase | work | effort | risk | gate |
|---|---|---|---|---|
| 0 Decide | owner answers section 5; write the conformance suite as `.ymm` + `.expected` (capture table, `TransferError` texts, move/copy equality with `--no-move`, cancellation, deadlock texts, aggregate order) | 3-4 | L | suite exists and fails |
| 1 VM state split | `TaskCtx`: value stack, frames, `runDepth`, hook stacks, current exception, `StackLife`, per-task `gc_head`/alloc counter, warning position, cancel flag; audit every `thread_local`/global listed in section 2; mark re-entrant `VM::run()` sites (`__copy__`, `__destruct__`, comparators, library callbacks) | 6-8 | H | `tests/run.sh` unchanged, bench within noise |
| 2 VM runtime, one worker | scheduler (FIFO run queue, back-edge budget), `spawn` both forms, `Task`, `Channel[T]`, scope-exit join, aggregate errors, transfer walk, cancellation, deadlock cases, `--deterministic`, timers (virtual clock), `sleep`, blocking `input()` as task suspension | 8-10 | M | suite green on VM |
| 3 Strict checker | capture rules, `Channel[T]` as a built-in generic, `TransferError` as compile errors with identical texts, rule S (last use) and the copy-in-loop note, lint for swallowed `CancelledError` | 5-6 | M | same texts as dynamic mode |
| 4 Native, one worker | `TaskContext` asm switch (x86-64, arm64, System V; Windows `.asm`/fibers later), stack slab with guard pages, software stack limit, runtime `ylang_rt` shared with the VM, monomorphised `Channel_T`; VM/native conformance on every test | 10-12 | H | native equals VM on the suite; ASan/UBSan clean; 100k blocked tasks within 8 KB each |
| 5 I/O | epoll/kqueue/IOCP integration for files, sockets, `input()`; timer wheel; FileStream handle is task-affine (below) | 6-8 | M | tests with a pipe and a timer |
| 6 Stdlib, book, tests | `docs/` chapter, `BOOK.md` section, `ymm explain` entries, `libtest.sh` coverage for libraries that touch tasks | 3-4 | L | |
| B1 Multi-worker native | `shared` bit and atomic counts, work stealing with per-worker magazines and remote free, `Mutex`/`RwLock`/`Atomic`, `Task.each`, `Thread.start`; TSan on 1..16 workers; gate: 1% on single-task benchmarks, 4x short-task throughput on 6 cores | 15-20 | H | design 13.5 gates |
| B2 Multi-worker VM | chunk caches per worker, locked memoised tables, frozen class/env tables; gate only if the VM counts prove non-atomic-by-default (2.7); else VM stays one worker | 10-15 | H | TSan clean, bench gate |

Total for phase A about 41-52 sessions; B about 25-35. Phase A is usable without B.

What must change in the VM core, concretely:

- **GC and refcounts.** One cycle-collector list per task instead of the global `gc_head` (design 12.2, 13.1); transfer relinks nodes. Frozen nodes are unlinked and freed by count only. `Value`'s `shared_ptr` stays; phase B needs only the freeze guard (`frozen` bit tested on every mutating path next to `isConst`) because counts are already atomic on the tested toolchain (to be verified, 2.7).
- **Globals and `thread_local` state.** Everything in the lists of section 2 either moves into `TaskCtx` (recursion depths, `active`/`copying` sets, `g_warnLine/Col`, `g_pendingWarning`) or becomes immutable after startup (`g_cloneDunders`, `g_shareInstances`, `g_scriptArgs`). A `thread_local` is wrong for a task that migrates or that is suspended in the middle of a guarded section; on one worker the first problem does not exist but the second does (two tasks interleaved inside `__copy__` share one `depth`).
- **The stack.** VM tasks get fixed-address value stacks carved from slab mappings (one 1 GB reserve in 64 KB slots, lazily committed), because `StackRefObject::get_ptr` hands out `Value*` that live across instructions. The VM's own call-depth limit (`g_maxCallDepth`, `vm.hpp:12`) becomes per task and gives `RecursionError` against the slot size. Native uses the guard-page plus software limit plan of design 13.4.
- **Builtins with hidden global state.** `Random`: three `static std::mt19937` in `src/methods.cpp` and one in `lib_typed.hpp:93` become one generator per task, seeded from the task id and the process seed; under `--deterministic=SEED` seeded from SEED so runs replay (this is a visible change: random numbers differ between versions of the VM; no program can depend on them today). `input()`/`FileStream`: reads suspend the task (phase 5); a `FileStream` has a destructor and an OS handle, so it is a `__destruct__` object and by rule B7 cannot be shared; sending one is `TransferError`; moving it through a channel is allowed when the sender gives it up (a move of a hooked type is otherwise forbidden, see Q9). Output streams: one lock per stream and the one-write rule of 3.2. `System.Args`, environment: read only after startup.
- **Closures.** A closure that captures `@n` cannot leave its task (design 10.1); `<<@const a>>` of a frozen value can. This reuses the capture machinery of `docs/closures.md` unchanged.
- **Destructors and dead refs.** Destructors run at scope exit inside the owning task (design 12.6); a task's stack slot is released only after `StackLife::kill`, so every leftover `@` raises `ReferenceError` as today, and R1 guarantees no other task holds one.
- **C++ standard.** Phase A and B fit C++17: `std::thread`, own stop flag, `.S` files for the switch. `std::jthread`, `std::latch`, coroutines need C++20 (Q8).

## 5. OWNER QUESTIONS

Each question stands alone. The recommendation is mine; the owner decides.

**Q1. Delivery order: single worker first, or parallel from the start?**
Option A: ship isolated tasks on one worker (version 1.0), add multi-worker later (1.1), with the transfer rules enforced from day one. Option B: build the multi-worker runtime in the first release. Recommendation: A. It gives waiting, background tasks, deterministic tests and the whole semantics for about two thirds of the effort, carries no atomics risk, and makes B a speed step that changes no program. Cost of A: no parallel speed-up in 1.0, so "parallel CPU work" waits for 1.1.

**Q2. How much of the design moves out of the first release?**
The design plus owner answers already put `Thread.start`, priorities with inheritance, `select`, `RwLock`, `Mutex`, `Atomic`, `Task.each/map/fold` into "version 1". Option A: version 1.0 is only `spawn`, `Task`, `Channel[T]`, scope-exit join, cancellation, errors, deadlock cases, `--deterministic`, timers; everything else is 1.1+. Option B: keep the whole accepted list in 1.0. Option C: A plus `select` (it is queue logic that works at one worker and channels are hard to use without it). Recommendation: C. Priorities, locks, atomics, `Task.each`, `Thread.start` have no value at one worker or need the multi-worker runtime.

**Q3. Preemption in the single-worker runtime.**
Option A: a task runs until it blocks or its loop back-edge budget runs out (deterministic budget counted in back-edges, default about 10,000, `--task-budget=N`). Option B: purely cooperative, a task runs until it blocks or calls `yield()`; a long loop starves everything else. Recommendation: A. Option B makes a background task that computes for a second freeze all timers; A costs one counter test per back-edge (design 5.7 item 11 targets 1-2%, not yet measured; this proposal asks the VM stage to measure it before it is promised).

**Q4. What `println` guarantees across tasks.**
Option A: every `print`/`println` call is one atomic write under a per-stream lock; order between tasks is the scheduling order (deterministic at one worker). Option B: additionally buffer per task and flush at task end or when the task blocks (output grouped per task, never interleaved by line, but delayed). Option C: no promise. Recommendation: A. B surprises users who watch progress output, and C allows split lines.

**Q5. `Mutex[T]` and `Atomic[T]`: needed at all in version 1?**
Option A: not in 1.0; shared mutable state is an owner task plus a channel (an actor); locks come with multi-worker in 1.1. Option B: in 1.0 although at one worker they only guard against interleaving at sync points. Option C: never; message passing and `let const` only, no locks in the language ever (smallest language, but a counter shared by 8 workers costs a message per update). Recommendation: A for 1.0, then decide B vs C with real multi-worker programs in hand.

**Q6. Function values (lambdas, function references) crossing a task boundary.**
A `function[...]` value looks the same statically whether or not it captured `@n`, so strict cannot reject the bad ones from the type alone. Option A: allowed when the lambda is written at the crossing site (`spawn`, `send`) with a visible capture list that strict can check; any other function value in a message is checked at run time and fails with `TransferError`; named top-level functions are always allowed. Option B: no function values in messages in 1.0 (compile error in strict). Option C: all dynamic. Recommendation: A.

**Q7. Is the multi-worker VM part of the plan, or native only?**
The design set a 10% overhead gate for a multi-worker VM and assumed the VM's counts are non-atomic until a second thread starts. My microbenchmark (section 2.7) shows `std::shared_ptr` is already atomic on this machine (glibc 2.44), so a multi-worker VM may cost nothing extra for counts, but still needs per-worker caches, locked tables and a frozen-class rule (design 13.2). Option A: native gets parallelism (B1), the VM keeps one worker and the blocking pool; the VM is a development and test runtime. Option B: both (B1 and B2). Recommendation: decide after phase 1 verifies the VM count policy; default A, because the owner's priority is a stable VM and a transpiler, and B2 touches the interpreter's hottest paths.

**Q8. Keep C++17 for the runtime?**
Option A: stay on C++17 (hand-written `.S` context switch, `std::thread` plus own stop flag, no coroutines). Option B: move the runtime library, not user code generation, to C++20 for `std::jthread`, `std::latch`, `std::barrier`. Option C: C++20 only for an optional later coroutine back end. Recommendation: A for 1.0; C stays open as the later coroutine option. Nothing in the design needs C++20 and the build matrix (MSVC, older GCC) stays unchanged.

**Q9. Moving hooked objects (a `FileStream`, any class with `__destruct__` or `__copy__`).**
Today the design never moves a hooked object (the move would be observable) and a copy of a `FileStream` is not possible. So a file handle can never reach another task. Option A: add an explicit hand-over syntax for exactly these (illustrative spelling, not decided: `send(move f)` or a `move` capture; the sender's variable becomes dead and raises `ReferenceError` if used), strict checks last use. Option B: file handles are task-local; another task needs its own `FileStream` opened by path. Option C: let `FileStream` opt in as a sync type (internally locked). Recommendation: B for 1.0 (nothing is lost: open the file in the task that uses it), revisit A when a library needs it.

**Q10. Detached tasks and process exit.**
When `main` returns while detached tasks still run. Option A: the process waits for detached tasks (they are joined at program end) unless `--exit-with-tasks`. Option B: the process exits at once and detached tasks are dropped without running `finally`. Option C: no detached tasks in 1.0 (everything is joined at its scope), so the question disappears. Recommendation: C. Structured lifetimes are the point; add `detach()` when a real program asks for it, with A as its rule.

**Q11. Task stack size and the limit on task count.**
Native tasks need a fixed stack slot (default 16 KB virtual, 4 KB resident, `--task-stack=`); a task that recurses deeper gets `RecursionError` (VM) or the guard-page crash message (native). Option A: 16 KB default, run flag, documented. Option B: 64 KB default (costs address space, not memory; fewer surprises with deep recursion and glibc calls). Option C: growable stacks by copying (rejected in the design: native references point into stacks). Recommendation: B for the default, since the resident cost stays 4 KB per task; ask the prototype to confirm with the guard page (design 13.4).

**Q12. Windows and macOS in version 1.**
The earlier go-ahead included MSVC Windows. The context switch needs a separate `.asm` file for MSVC x64 (or Windows fibers), and macOS needs symbol-underscore and `madvise` differences, neither of which the prototype ran. Option A: Linux x86-64 plus arm64 (assembled, never run) in 1.0; Windows and macOS follow with their own gates. Option B: Windows and macOS in 1.0. Option C: VM tasks on all platforms in 1.0 (they need no assembly), native tasks on Linux first. Recommendation: C.

**Q13. Should `Channel[T]` copy large messages, or should the checker push users to `let const`?**
A send deep-copies unless the value is frozen or the compiler proves last use. A 100 MB list sent in a loop is 100 MB per message. Option A: copy, with the compile-time note "'big' is copied into N tasks; make it 'let const' to share it" (design 10.3, note level only). Option B: make the note a warning (an error under `--release`) for sends or spawns inside a loop of a variable declared outside it. Option C: no note. Recommendation: A. The owner already decided notes stay notes (design 10.10 g); B is cheap to turn on later.

**Q14. Go-ahead and the first slice.**
Option A: start phase 0 and 1 only (conformance suite and the VM state split; no behaviour change for any program, and the split is useful by itself because it removes hidden global state). Option B: wait. Option C: start the whole of phase A. Recommendation: A when the owner is ready; it is the only step with no language change.

## 6. Differences from `docs/concurrency-design.md`

The design stays the semantic reference. This proposal changes only these points, all for the owner to accept or reject above:

1. **Order and scope of version 1** (Q1, Q2): 1.0 single worker with the full transfer rules; locks, atomics, priorities, `Thread.start`, `Task.each` move to 1.1.
2. **VM count policy** (2.7, Q7): design 12.2 says libstdc++ makes `shared_ptr` counts atomic only once the process is multi-threaded. On glibc 2.44 here they are atomic from the start (4.8 ns versus 2.5 ns for the single-thread policy). To be verified on the real VM binary; if it holds, the "10% VM gate" and "single worker by default" reasoning of design 12.2 item (1)-(3) loses its premise.
3. **Thread-local state is a bug source for tasks, not a help** (section 4): the design lists `gc_head` and caches but not the `thread_local` recursion guards; they must move into `TaskCtx` even at one worker.
4. **Strict cannot prove sendability of function values** (Q6): the design says strict checks capture modes at compile time; that holds for the `spawn` capture list, not for a lambda that arrives as a value.

## 7. What was not checked

- No build or test was run for this proposal. Only a one-file microbenchmark of `shared_ptr` policies in `/tmp` (deleted after use), on a loaded machine (load about 4.6), uncontended, one pinned core.
- The VM binary's actual count policy was not inspected (2.7).
- Contended-count cost, the back-edge budget cost and all multi-worker numbers are estimates or the untuned prototype rows.
- Effort figures are guesses scaled from earlier sessions; the prototype did not cover arm64 execution, Windows or macOS.
- External references are those of the design (sections 10.11, 12.9); none was re-fetched here.

## 8. Decided 2026-12-20

The owner answered all fourteen questions. Where an answer differs from the recommendation, the plan above is updated by this section (the earlier text is kept so the reasoning stays readable).

| Q | Decision |
|---|---|
| Q1 | Single worker first: version 1.0 is isolated tasks on one worker; many workers are 1.1. |
| Q2 | 1.0 = `spawn` (both forms), `Task`, `Channel[T]`, scope-exit join, cancellation, errors, deadlock detection, `--deterministic`, timers, and `select`. Priorities, `Task.each/map/fold`, `Thread.start` and `RwLock` are 1.1. |
| Q3 | Back-edge budget preemption (option A). Cost measured in phase 1 (section 9). |
| Q4 | `println`/`print`: one atomic write per call under a per-stream lock (option A). |
| Q5 | `Mutex[T]` and `Atomic[T]` ARE in 1.0 (option B; the recommendation was A). |
| Q6 | A lambda written at a `spawn`/`send` site is checked there; any other function value is checked at run time and fails with `TransferError`; named functions always cross (option A). |
| Q7 | Native multi-worker first (B1); decide about a multi-worker VM after the phase 1 measurements (section 9.2). |
| Q8 | C++17 for the runtime. |
| Q9 | `FileStream` is task-local (option B). |
| Q10 | No detached tasks in 1.0 (option C); `t.detach()` does not exist yet. |
| Q11 | 64 KB task stacks (option B). |
| Q12 | VM tasks on every platform, native tasks on Linux first (option C). |
| Q13 | Big sends: the compile-time note only (option A). |
| Q14 | Phases 0 and 1 now (option A). |

Consequences for the plan:

1. **`Mutex[T]` and `Atomic[T]` move from phase B to phase A** (sections 3.1, 3.5, 4). At one worker they guard against interleaving at sync points (every sync operation is a `--deterministic` scheduling point, design 12.1), and they fix the API before 1.1. The design's `Mutex` guard rules (an `@` reference that dies at scope exit, cannot be captured) and `Atomic` (`add`/`sub` raise `OverflowError`, `wrapping_*` wrap) apply unchanged. `RwLock[T]` stays 1.1. The multi-worker work of 1.1 then only has to make their implementation thread safe.
2. **`select` is in 1.0** (Q2, option C of the proposal plus the owner's item list in Q5): design 10.8 applies. The case order, `else`/`after` and the "unchosen send is not consumed" rule are in the conformance suite.
3. **Phase 0 test list** therefore includes `Mutex`, `Atomic` and `select` programs; they are in `tests/concurrency/` (section 9.1).
4. **Phase 2 effort** grows by about 3-4 sessions for `Mutex[T]` and `Atomic[T]` (typed `Atomic[int8]` ... `Atomic[uint64]`, `bool`; the fixed-width overflow rules are already specified).
5. Q10 removes the detached-failure flags (`--detached-errors=...`) from 1.0 and the "`detach()`" row of the `Task` method list in 3.2.
6. Q12 means the phase 4 "native one worker" work is Linux x86-64 (arm64 assembled only); the VM runtime of phase 2 must not use any platform specific code.

## 9. Phase 0 and 1 results (2026-12-20)

### 9.1 Phase 0: the conformance suite

`tests/concurrency/` holds 35 programs for the 1.0 semantics, each a `NAME.ymm` with a `NAME.expected` (program output plus `rc=N`), and a runner `tests/concurrency/run.sh [ymm] [--try-pending]`. A first line `~ pending: <phase and reason>` marks a test whose feature does not exist yet: the runner prints `PENDING` and does not run it, so the suite documents the spec without failing CI. `~ flags: ...` adds `ymm` flags (`--deterministic=0`, `--deterministic=0..100`, `--no-move`). With `--try-pending` the pending programs are run; one that already passes is reported `PENDING-PASSES` (remove its pending line). Exit status 1 only for a failing non-pending test or a malformed one. The suite runs in `scripts/checks_for_change.sh` (when `src/`, `include/` or the suite change) and in the `portability.yml` CI job.

Programs (all pending except the last):

| area | tests |
|---|---|
| spawn and capture table (design 3.1) | `spawn_function_join`, `capture_copy`, `capture_const_shared`, `lambda_transfer`, `frozen_graph_shared` |
| `TransferError` cases | `transfer_ref_capture`, `transfer_return_ref`, `transfer_closure_ref`, `filestream_task_local`, `task_failed_error` |
| channels | `channel_basic`, `channel_closed`, `channel_timeout`, `select_basic`, `select_send_not_consumed` |
| lifetime, errors, cancellation | `scope_exit_join`, `task_error_join`, `aggregate_order`, `cancel_basic`, `cancel_sticky`, `cancel_scope_error`, `completion_order` |
| deadlock | `deadlock_quiescence`, `deadlock_join_cycle`, `deadlock_timer_not_error` |
| determinism and time | `deterministic_lost_update`, `deterministic_same_seed`, `sleep_virtual_clock`, `random_per_task`, `println_whole_lines` |
| move versus copy (design 10.3) | `move_equals_copy` (`--no-move`), `copy_hook_never_moved` |
| sync types (Q5) | `mutex_guard`, `atomic_ops` |
| limits | `task_recursion_limit` (64 KB slot) |
| runs today | `state_guards`: self-containing list, nested equality, 1100-deep nesting, a 30,000-node chain freed, `__copy__`, `shuffle`/`sample`; it pins the phase 1 state split |

Provisional: every `TransferError`/`DeadlockError`/`TaskFailedError` text that the design does not spell out (marked "text provisional" in the program's pending line), the seed that `deterministic_lost_update` finds, and the interleaving in `deterministic_same_seed` (the expected files are written by hand from the design; phase 2 regenerates the seed-dependent ones and reviews them). Rule used by the programs at one worker: `spawn` queues the task and the parent runs on until it blocks (join, recv, sleep, `yield()`, scope end); ready tasks start in FIFO order.

Not covered yet (phase 2 adds them with the runtime): the 10M-task leak run, ASan runs of stack release, the transfer-copy statistics (`--trace-transfer`), `Task.each`/priorities/`RwLock`/`Thread.start` (1.1), 8-joiner `__copy__` concurrency (needs workers).

### 9.2 Phase 1: the VM state split

No behaviour change for any program. The hidden interpreter state that used to sit in `static thread_local` locals and process globals moved into one object, `TaskCtx`, in `include/ylang/objects.hpp` (`taskCtx()` returns the current one). Today there is one context and the pointer never changes; phase 2 switches it, and the hot part, when it switches tasks.

The state is split in two for speed. `TaskHot` is plain integers and pointers, constant-initialised, held in the global `g_hot`: it always holds the state of the task that RUNS, accesses compile to the same single load as the old globals, and `TaskCtx::suspend()/resume()` copy it out and in on a switch. The containers are in `TaskCtx` and reached through `taskCtx()` (created on first use, because another translation unit may allocate an object before this header's initialisers run).

State moved (before -> after):

| state | where it was | now |
|---|---|---|
| cycle-collector list `gc_head`, `gc_alloc_count`, `gc_delete_count`, `gc_cursor` | inline globals, `objects.hpp` | `g_hot.gcHead/gcAllocCount/gcDeleteCount/gcCursor` |
| `gcKillTarget` (`delete` sweep) | inline global, `vm.hpp` | `g_hot.gcKillTarget` |
| `activeVMs` (the VMs running on this task) | inline global, `vm.hpp` | `TaskCtx::activeVMs` |
| `VM::run` nesting depth (500) | `static thread_local`, `vm.cpp` | `g_hot.runDepth` |
| `NestGuard` depth (1000) | `static thread_local`, `objects.hpp` | `g_hot.nestDepth` |
| `strictEquals` depth and the pair set | 2x `static thread_local`, `objects.cpp` | `g_hot.eqDepth`, `TaskCtx::eqActive` |
| hash depth and object-in-object hash depth | 2x `static thread_local`, `objects.cpp` | `g_hot.hashDepth`, `g_hot.hashInstDepth` |
| `__display__` recursion depth | `static thread_local`, `objects.cpp` | `g_hot.instTextDepth` |
| REPL echo and `valueToString` "active" sets (`<self>`) | 2x `static thread_local` sets, `vm.cpp`, `objects.cpp` | `TaskCtx::replActive`, `TaskCtx::toStringActive` |
| `freeDeep` depth and backlog | `static thread_local`, `objects.hpp` | `g_hot.freeDepth`, `TaskCtx::freeBacklog` |
| `markObject` depth, draining flag, pending list | 3x `static thread_local`, `vm_ops.cpp` | `g_hot.markDepth/markDraining`, `TaskCtx::markPending` |
| instance-field free depth and backlog | 2x `static thread_local`, `vm_ops.cpp` | `g_hot.destroyDepth`, `TaskCtx::destroyBacklog` |
| objects whose `__copy__` runs | `static thread_local` vector, `vm_ops.cpp` | `TaskCtx::copying` |
| dead-reference target `tomb` | `static thread_local Value`, `objects.cpp` | `TaskCtx::tomb` |
| destructor depth and the pending destructor warning | file-level globals, `vm_ops.cpp` | `g_hot.destructorDepth`, `TaskCtx::pendingDestructorWarning` |
| `g_pendingWarning`, `g_warnLine`, `g_warnCol` | globals, `vm.hpp`, `vm_ops.cpp` | `g_hot.pendingWarning/warnLine/warnCol` |
| 4 random generators (3 `static std::mt19937` in `methods.cpp`: list `shuffle`, `sample` for lists and for tuples; 1 in `lib_typed.cpp`) | function statics, each seeded separately | one `TaskCtx::rng()` (seeded from `std::random_device` on first use) |

Audited and left where they are, with the reason (phase 2 must decide each):

- **Code-object caches** (`Chunk::globalCache`, `Chunk::attrCache`, function call caches, quickened bytecode): owned by the chunk and shared by every task by design; they change nothing about task state but need per-worker copies or locking in a multi-worker VM (design 13.2). Not touched.
- **`g_classEpoch`, `g_envShape`**: process-wide invalidation stamps for those caches; shared by every task. Not touched.
- **Configuration set once at start**: `g_maxCallDepth`, `g_scriptArgs`, `g_cloneDunders`, `g_shareInstances`, `g_fixedRelease`. Immutable after startup; nothing to move.
- **Destructor registry** (`destructibles()`, `destructSeq` in `vm_ops.cpp`): the table of live objects with `__destruct__` for the exit pass. Process-wide on purpose; under per-task domains it becomes per-task (design 13.1). Left.
- **`borrowedStr`** (`vm.cpp`): a pointer compared, never dereferenced, set and read within one instruction pair. Left (a task switch cannot happen between the two uses).
- **`loadDepth` (bytecode loader), `importedFiles`/`expandingMacros` (lexer)**: compile and load time only, not run by tasks. Left.
- **`fixed.cpp` `seen` (warn once per mix)**, `error_runtime.cpp` registry and class index, `methods_ext.cpp`/`methods.cpp` method-name tables, `ffi_cache`: process-wide caches or tables filled on first use; need a lock in a multi-worker VM, nothing for one worker.
- **Native strict runtime** (`strict_rt.hpp`: `disp_depth`, `hk_stack`, `active`, `nest_depth`, `gc_ticks`): out of scope (VM state split); phase 4 does the native equivalent.
- **What still lives in `VM`**: the value stack, frames, `stackLife`, `runChunks`. These are per VM object already; phase 2 gives each task its own VM-level stack as planned (section 4).

ABI: `YLANG_ABI_VERSION` is 2. A library built against the old headers inlines `HeapObject`'s constructor and so wrote to its own copy of `gc_head`; refusing it with the usual "rebuild the library" message is the safe outcome.

### 9.3 Measurements

All on the dev machine (12 cores, other jobs running, load 8-18), `taskset -c 3`, minimum of 5-11 interleaved runs, `perf stat` on user-space instructions and cycles. Instruction counts are exact; cycle counts carry about +-3% layout and load noise (the VM is one huge computed-goto function: a rebuild that changes no executed instruction still moves some benchmarks by a few percent either way). Benchmarks: `tests/bench/*.ymm` (17 programs), LTO release builds, g++, glibc 2.44.

**State split, before versus after** (base = `1fa769dd`, new = phase 1). Instructions: identical to the million on 11 of 17 benchmarks; -0.15% (`builtin_methods`), -0.23% (`dunder_add`), -0.06% (`module_call`), +0.15% (`field_write`), +0.04% (`private_fields`), -2.4% on the 248M `str_concat` (noise of random-seed and allocation). Cycles, new versus base:

| bench | delta | bench | delta |
|---|---|---|---|
| builtin_methods | -6.8% | loop_typed | +1.4% |
| call_loop | -0.3% | loop_untyped | +0.5% |
| dunder_add | -1.0% | loop_while | +3.0% |
| field_read | -0.5% | method_call | -1.3% |
| field_write | +0.6% | method_inherit | -1.8% |
| general_fib | +1.0% | module_call | -1.1% |
| general_loop | +1.0% | private_fields | -0.2% |
| list_sum | +1.9% | str_concat | +0.7% |
| loop_nested | +0.7% | mean of 17 | -0.1% |

Verdict: no measurable slowdown (identical instruction counts, mean cycle delta -0.1%); the individual deltas of -6.8% .. +3.0% are layout noise. A first version of the split put everything behind one lazily created `taskCtx()` pointer and cost +1.4% instructions on call-heavy loops (and +9% .. +15% cycles in one noisy run); it was replaced by `g_hot` for that reason.

**VM `shared_ptr` count policy, measured on the real `ymm` binary.** Correction to section 2.7: the VM's counts are NOT atomic in a single-threaded process. libstdc++ chooses per call through `__libc_single_threaded` (glibc 2.32+; read with `gdb` on `ymm` at the first `VM::run`: `1`) and takes the non-atomic path while the process has never created a thread. The 2.7 microbenchmark measured 4.8 ns for `std::shared_ptr`, the atomic cost; it must have run with a thread or built so that the dispatch took the atomic path (not checked which). To get the cost on the real VM, the same binary was run with and without an `LD_PRELOAD` library that starts one idle thread (`__libc_single_threaded` becomes `0`, counts become `lock`-prefixed). Cycles, atomic versus current:

| bench (copies Values) | atomic | bench | atomic |
|---|---|---|---|
| field_read | +42% | dunder_add | +32% |
| private_fields | +37% | field_write | +31% |
| method_inherit | +38% | method_call | +36% |
| list_sum | +26% | module_call | +16% |
| builtin_methods | +15% | str_concat | +4% |
| loop_* , general_loop, general_fib, call_loop | -0.2% .. +3.6% (they copy no handle) | | |

So the moment a second thread exists in a VM process, programs that copy Values (field access, method calls, collections) run 15-42% slower. Consequences: (1) design 12.2's premise ("VM counts are non-atomic until a second thread exists") is correct, and 2.7's reading of it was wrong; (2) a multi-worker VM breaks the 10% gate of design 12.2 on 9 of 17 benchmarks unless the counts are replaced (a `shared`-bit scheme costs a branch per count change in a `Value` copy, which the VM cannot add cheaply because `Value` holds `std::shared_ptr`); (3) this supports the owner's Q7 decision to build native multi-worker first: the VM stays one worker, and any thread the VM process starts for I/O or timers (phase 5) must not start before a task needs it, or it must not touch Values. A VM that starts a helper thread only for I/O still makes every count atomic for the rest of the process: phase 5 should use `epoll` in the worker thread, not a helper thread. Not verified: libstdc++ on glibc older than 2.32 (the dispatch there uses `__gthread_active_p`, true once libpthread is linked, which is always since glibc 2.34); MSVC's STL counts are always atomic; libc++ counts are always atomic.

**Back-edge budget counter** (Q3). Prototype: `-DYLANG_BACKEDGE_BUDGET` (off by default, `YLANG_BACKEDGE_TICK()` in `src/vm.cpp`) decrements `g_hot.backedgeBudget` at the two loop back-edge instructions (`OP_LOOP`, `OP_Q_POP_LOOP`) and on zero refills it to 10,000 and counts an expiry (checked: `loop_untyped`, 20M turns, 2000 expiries; phase 2 switches tasks there instead of counting). Cost, budget build versus default build, same noise caveats:

| bench | instructions | cycles |
|---|---|---|
| loop_untyped | +2.3% | +0.4% |
| loop_while | +3.6% | -0.2% |
| loop_nested | +2.7% | +2.5% |
| loop_typed | +2.1% | +0.6% |
| general_loop | +2.3% | +1.3% |
| list_sum | +1.5% | -1.2% |

About 4 to 8 extra instructions per loop turn (load, decrement, store, branch; the existing `gcAllocCount` test at the same instruction already reads `g_hot`). Cycle cost is +1% on average, inside the layout noise, on loops whose body is only a few instructions (these benchmarks are the worst case: real loop bodies are longer). The design target of 1-2% (design 5.7 item 11) holds on cycles. The counter is a plain `int` because tasks switch only at one worker; function calls do not tick (a deep recursion without a loop never expires, so phase 2 must also tick on calls, one more test per call, or accept that recursion is a cooperative section; to be measured then).

### 9.4 What phase 2 needs

1. **Task switching.** `TaskCtx::suspend()/resume()` exist and copy `g_hot`; the pointer `g_taskCtx` must be switched with it. Add the per-task VM-level state next to them: value stack and frames (today members of `VM`), `runChunks`, `stackLife`, the hook stacks, the current exception, the cancel flag, the grace deadline (design 12.7 item 7).
2. **Per-task collector list.** `g_hot.gcHead` is already per task through `suspend/resume`; `VM::gc_collect()` must walk the running task's list only and mark from that task's roots (it marks from `activeVMs` of its own context: already per task now). Transfer relinks nodes (design 13.1). The threshold `gcAllocCount > 50000 && activeVMs.size() == 1` stays per task.
3. **Re-entrant `VM::run()` sites.** `__copy__`, `__destruct__`, comparators, library callbacks run a nested VM on the same task (`TaskCtx::activeVMs`). A task must not switch while one is on the stack unless its VM stack lives in the task (the plan's "pinned `run()`" rule, design 6.1). They are the call sites of `bindCopyHook`, `tryCastDunder`, `runDestructor`, `markObject`'s callers and every `activeVMs.back()` use in `vm_ops.cpp`.
4. **The VM must not become multi-threaded** before phase B: any thread, even an idle one, makes every `shared_ptr` count atomic (15-42% on object-heavy programs). I/O and timers (phase 5) belong in the worker thread (`epoll`, `timerfd`), not in a helper thread; `Thread.start` (1.1) is the only place a second thread may appear, and it must be started lazily.
5. **Back-edge tick on calls.** Loops tick; calls do not. A runaway recursion needs a tick at call or the stack-limit check; measure it with the call benchmarks.
6. **Libraries.** ABI is 2. A C++ library that allocates objects on a task other than the one that loads it is not handled; phase 2 treats library calls as running on the calling task (design 3.4 "thread-affine").
7. **Not yet split, to decide in phase 2** (listed in 9.2): the destructor registry (per task once domains exist), code-object caches (shared, read-mostly: fine at one worker), `borrowedStr`.
8. **The conformance suite** becomes the gate: remove the `pending` line of each program as its feature lands; the seed-dependent expectations (`deterministic_*`) are regenerated and reviewed at that point.

## 10. Native task runtime

Status 2026-12-20 (branch `conc/native-rt`): the native runtime foundation exists and is tested. No language, checker or emitter change; the VM side (branch `conc/phase2`) is independent.

Files: `include/ylang/task_rt.hpp`, `src/task_rt.cpp`, `src/ctx_switch_x86_64.S` (`src/ctx_switch_aarch64.S` assembles with clang, never run, not built), tests in `tests/native_rt/` (`run.sh [asan] [NAME...]`). CMake target `ylang_task_rt` (Linux x86-64 only). The header stops with `#error "native tasks not available on this platform yet"` anywhere else; every other platform keeps VM tasks (Q12, option C).

What is there: stackful tasks on pooled 64 KB stacks (virtual; `set_task_stack`, the future `--task-stack=`), one guard page per slot for the first 20000 slots (VMA limit; later slots rely on `ys::stack_check()`), SIGSEGV handler on an alternate stack that prints the VM's RecursionError text and exits with status 1; hand-written switch (rbx, rbp, r12-r15, MXCSR, x87 control word) plus a save and restore of the C++ exception globals and `errno` per switch (a task that yields inside a `catch` block would otherwise corrupt another task's exception state); one worker; run queue (FIFO, or seeded pick under `set_deterministic(seed)` with a virtual clock and the 1/4 switch chance at sync points); timers (ordered map) driven by `timerfd` + `epoll`; `wait_fd`; `WaitList`, `block_on`, `wake_one/all`; `Channel<T>` (bounded, capacity at least 1, close, `ClosedError`); `Handle` with `join` (rethrows the task's exception) and `cancel` (flag, checked at every switch point and by `task_tick`, wakes the task from any wait); `TaskLocal<T>` for the runtime's `thread_local`s; `task_tick()` (one decrement and branch); deadlock detection by quiescence (blocked tasks are cancelled and unwound, then `run` throws `DeadlockError`); exceptions never cross a task boundary uncaught (caught at the task entry, stored for the joiner; unjoined failures are reported on stderr).

Measured (i7-10750H, g++ 16.2, `-O3`, load average about 4, so read as upper bounds): 18.8 ns per switch, 37.6 ns per `yield` (task to scheduler to task; the prototype measured 37), 100 ns per spawn+run+join of a short task with warm slots (9.9 M tasks/s on one core; the prototype's multi-worker scheduler on one worker did 6.5 M/s, its simple one 17.8 M/s; this runtime also allocates a join state per task and stores a `std::function`), 1.5 us for a spawn onto a never-used slot (page faults), 4162 bytes resident per blocked task (100k tasks), 103 ns per channel ping-pong round trip, 1.3 ns per iteration of a loop with `task_tick()` and one task. Under ASan+UBSan all tests pass with leak detection on.

Not done (on purpose): rendezvous channels (capacity 0), `select`, priorities, shielded cleanup grace, multi-worker, timer wheel (a map is enough at this count), arm64 run, Windows and macOS.

## 11. Phase 2 results (2026-12-20)

Owner GO (2026-12-20) for 1.0 on one worker. Built: see `docs/concurrency.md` (what works) and `docs/longtail.md` ("Concurrency phase 2"). Decisions taken while building, for the owner to confirm:

1. **One heap, one collector list for all tasks** (not a list per task, section 9.4 item 2): at one worker there is nothing to relink at a transfer, and the collector marks from every task's roots. It runs only while no task sits inside a nested VM run (a native callback), so a blocked `for v in ch` loop delays collection of cycles (reference counting still frees everything else). Per-task domains come back with workers (1.1).
2. **Stackful with ucontext / fibers** (not a resumable `run()`): a task may block inside a nested `run()` (a comparator, `__copy__`, the iterator of `for v in ch`) with no "pinned run" rule. Switch cost 300 ns (ucontext), irrelevant next to VM instructions.
3. **The scope-exit join is the destructor of the handle** returned by `spawn` (ruling 2026-12-14); it blocks the task that drops the handle. Errors are raised through the existing pending-warning slot (checked at function return, `try` exit). A scope that exits by an error cancels its running tasks; their errors are dropped (design 12.6 lists them in the aggregate: open). `return` past a task joins without cancelling (design: cancel).
4. **Cancel shield**: `CancelledError` raised in a task shields its handler until `__shield_end()` (the compiler adds it at the end of `finally` and `catch CancelledError`), at most `--cleanup-grace` seconds (default 5), then the next wait raises again. Not the design's summed budget over nested blocks.
5. **Language details that differ from the design text**: the mutex guard is `let n = m.lock()` (there is no `let @n`); a write through an `@const` capture is already a compile-time error; `Channel[T]()` without a capacity is a rendezvous channel (capacity 0).
6. **Cost without tasks**: one load and one branch (`g_concActive`) per loop turn and call: +0.1..+1.4% instructions. The counter itself runs only after the first spawn, so the owner's "counter only while more than one task is alive" rule holds for the decrement; the flag test stays.

