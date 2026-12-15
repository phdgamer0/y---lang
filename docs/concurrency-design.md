# y-- concurrency: design draft

Status: DRAFT for discussion (2026-12-15). Nothing here is implemented or decided. Inputs: the owner's `docs/ymm_concurrency_findings.md` and the independent report `../ymm_concurrency_research.md`. This draft is the language session's proposal; open questions are at the end.

## 1. Goals

- Simple: one way to start concurrent work, no `async`/`await`, no new type-level traits to learn.
- Safe: no data races in strict or dynamic mode, by construction, not by convention. No claim that refcounting makes sharing safe.
- Light and fast: our own runtime (C++17, no dependencies), tasks cheaper than goroutines, no allocation per spawn in the steady state.
- Same behaviour in the VM and in native builds, like everything else in the language.
- Something of its own: the binding sigils (`@`, `$`, plain, `@const`) and capture lists `<<...>>` that y-- already has are the whole sharing contract.

## 2. The model in one paragraph

A task owns its objects. Nothing mutable is shared between tasks except the sync types (`Mutex`, `RwLock`, `Atomic`, `Channel`, `Task`). Frozen values (`let const`) are shared read-only with no copy and no lock. Everything else that a task needs is copied into it, or moved when it is the variable's last use. What a task gets is written with the existing capture list. A task is an object, objects are destroyed at scope exit, so a task is joined at the closing `}` of the scope that started it. Blocking operations suspend the task, never the worker thread.

## 3. Syntax

### 3.1 Starting a task

```
let const config = load_config()
let hits = Atomic(0)
let results = Channel[int](64)
let data = [1, 2, 3]

spawn<<@const config, @hits, @results, data>>: {
   hits.add(1)
   results.send(length(data) + config.port)
}
```

`spawn` is the only new keyword (open question 1: keyword or library call). The capture list is the closure capture list of D102/D103 with one extra rule per mode:

| Capture | Across a task boundary | Cost |
|---|---|---|
| `x`, `$x` | the task gets its own copy | a copy; free when it is `x`'s last use (the compiler moves it) |
| `@const x` | read-only sharing of a frozen (`let const`) value | none |
| `@x` | only when `x` is `Mutex`, `RwLock`, `Atomic`, `Channel` or `Task` | the synchronisation itself |
| `@x` on anything else | strict: compile error; dynamic: error at `spawn` | - |
| `*`, `@*`, `$*` | expanded to explicit names first, then the rules above | - |

A function form for calling an existing function:

```
let t = spawn work(5, $big)      ~ arguments follow the same rules as captures
let r = t.join()                  ~ waits, returns the result or re-raises the task's error
```

### 3.2 Lifetime: joined at scope exit

```
define function main(): {
   let a = spawn<<>>: { return fib(30) }
   let b = spawn<<>>: { return fib(31) }
   println(a.join() + b.join())
}                                  ~ any task not yet joined is joined here
```

- The task handle is an object; destruction at scope exit (ruling 2026-12-14) joins it. No task outlives the scope that started it unless detached explicitly (`t.detach()`, which needs its captures to be copies or `@const`).
- An error in a task is re-raised by `join()`; a task joined at scope exit that failed raises there (open question 4: aggregation when several fail).

### 3.3 Sync types (library, `import Sync`)

```
let counter = Mutex(0)
spawn<<@counter>>: {
   let @n = counter.lock()        ~ the guard is a reference; the lock is held while it lives
   n = n + 1
}                                  ~ guard dies at scope exit: unlocked
```

- `Mutex[T]` owns its value. The only way to the value is the guard, and the guard is an `@` reference: using it after its scope raises `ReferenceError` (the existing dead-reference rule). A guard can not be captured by `spawn` or stored in a container.
- `RwLock[T]`: `read()` gives `@const` guards (many at once), `write()` an `@` guard.
- `Atomic[T]` for `int`, fixed-width ints, `bool`: `load store add sub exchange compare_exchange`; sequentially consistent only in version 1.
- `Channel[T](capacity)`: `send recv close`, `for v in ch do:` until closed; bounded by default. A sent value is moved or copied by the capture rules.
- `Task`: `join detach cancel done`.

### 3.4 Cancellation and errors

- `t.cancel()` sets a flag; the task gets `CancelledError` at its next suspension point or loop back-edge check. `finally`, destructors and lock guards run normally. There is no forced kill.
- An uncaught error in a task ends that task and is re-raised by `join()`.

### 3.5 No `async` / `await`

Blocking library calls (`recv`, `send` on a full channel, `lock`, `join`, `sleep`, socket and file reads) suspend the task and let the worker run another one. Every function stays an ordinary function; nothing is coloured. `yield()` (library) gives up the worker voluntarily.

### 3.6 OS threads

`Thread.start(f, args)` for work that must own a real thread (thread-affine FFI, a dedicated loop). Same capture/argument rules, same join-at-scope-exit.

## 4. Safety: what is guaranteed and what is not

Guaranteed (both modes): no two tasks can reach the same mutable object except through a sync type; `@` references never cross a task; a lock guard can not outlive its scope or leave its task.

How: strict checks capture modes and types at compile time. Dynamic mode checks at `spawn` (one walk over the captured values' types; frozen values are marked when frozen, so the check is a flag test) and refuses `@` to a non-sync value.

Not guaranteed: deadlock freedom (detected, see 6.3); fairness beyond "no starvation by the scheduler"; anything an FFI library does (libraries are thread-affine unless they declare otherwise; open question 6); logical races between separate lock sections (same as every language).

Module globals: must be `let const` or sync types when tasks are used; a plain mutable global is reachable only from the main task (open question 5).

## 5. Runtime (`ylang_rt`, own implementation, C++17)

### 5.1 Scheduler

- One worker thread per core (configurable). Each worker: a 256-slot lock-free ring of runnable tasks, a "run next" slot (a task woken by the running one runs next, good for channel ping-pong), a small global injection queue checked every N ticks.
- An idle worker steals half of another worker's ring. At most half of the workers search at once.
- Parking: futex (Linux), `WaitOnAddress` (Windows), `os_unfair_lock`/`__ulock` or condition variables (macOS).
- Blocking pool: separate threads for blocking FFI calls; a worker pinned by a hook (6.1) is replaced by a spare.
- No global lock on the spawn/run path. Task records come from per-worker free lists.

### 5.2 VM tasks

A VM task = its value stack, frames, instruction pointer, handler stack and run depth. Suspending is saving these; resuming is restoring them. The value stack must keep a fixed address (references point into it), so each task reserves its stack as virtual memory and commits it as it grows. Expected size per idle task: a few hundred bytes plus the committed stack pages (to be measured).

### 5.3 Native tasks

Version 1 is stackful: each task runs on a small pooled stack (size to be measured, 16-64 KB, committed lazily) with a hand-written context switch for x86-64 and arm64 (System V and Windows ABIs), Windows fibers as a fallback. Stacks can not be moved or grown by copying (native `@` references point into them), so deep recursion uses the existing depth limit and RecursionError. Stackless lowering (state machines or C++20 coroutines) can come later behind the same task interface without changing the language.

### 5.4 Refcounts

Native code keeps today's non-atomic refcounts: a task's objects are touched by one task at a time, and a task moves between workers only at a synchronising hand-off. Frozen shared values and sync types use a separate atomic pointer type. This is the main speed argument for isolation.

### 5.5 Deterministic mode

`ymm --deterministic=SEED`: one worker, a seeded pseudo-random choice among runnable tasks, so every interleaving bug can be replayed. Also the way the runtime's own tests run.

### 5.6 Deadlock detection

The runtime keeps a wait-for graph of tasks blocked on locks, channels and joins. A cycle (or all tasks blocked) raises `DeadlockError` naming each task's source line and what it waits for, in the usual error format.

## 5.7 Performance strategy: where y-- can beat Go, Tokio and std::thread

Targets to prove with benchmarks, not promises. They rely on what only y-- knows: tasks are isolated, captures are explicit, and strict native sees the whole program.

Memory per task:
1. Non-blocking tasks borrow the worker's stack. If the compiler proves a spawned function never reaches a blocking call, the task runs to completion on the worker's stack: cost = a recycled task record (~64 bytes). Go always gives a goroutine at least 2 KB of stack; Tokio heap-allocates a future per task.
2. Exact-size stacks for blocking tasks. Strict native knows the call graph: without recursion the maximum stack depth is computable, so the task gets exactly that (often under 1 KB). Recursive tasks use segmented stacks that link new segments instead of copying (native `@` pointers stay valid), with the last freed segment cached per task against Go's old hot-split thrashing.
3. Stackless later: blocking tasks lowered to state machines holding only the values live across suspension points (often under 100 bytes, Tokio's level) without `async` in the language.
4. A VM task is only data: value stack, frames, ip (a few hundred bytes plus its values), no OS stack.

Allocation:
5. A memory region per task. Isolation means a task's objects are reachable only from that task, so it allocates from its own bump region (a pointer bump) and frees the region at once when it ends. Values leaving the task are already moved or copied at the boundary. Objects with `__destruct__` are tracked separately so destructors still run.
6. No allocation per spawn: task records and stacks come from per-worker free lists (Tokio allocates per spawn; Go reuses dead goroutines too).
7. Refcounts stay non-atomic inside a task (Rust's `Arc` pays an atomic per clone/drop; Go pays GC write barriers).

Scheduling:
8. Inline join: joins happen at scope exit; a child not yet started when the parent joins is run inline on the parent's stack (Cilk/Rayon style): no queue, no switch.
9. Lazily split parallel loops (`Task.each(xs, f)`): one task splits its range only when a worker is idle and steals half; a million items cost a few splits, not a million spawns.
10. Direct hand-off on channels: a send to a waiting receiver switches straight to it on the same worker.
11. Preemption by a countdown in a register checked at loop back-edges (Go needs signals; Tokio has none).
12. io_uring on Linux for batched I/O submission and completion (Go and Tokio core use epoll); epoll/kqueue/IOCP elsewhere.
13. Per-worker structures padded against false sharing, hierarchical timer wheel, optional worker pinning, lock-free ring queues.

Limits: CPU-heavy VM code stays slower than compiled Go or Rust (the speed claims are for native; the VM competes on memory and switch cost); a hand-tuned C++ pool for one fixed job stays hard to beat on raw throughput; items 2, 3 and 5 need strict mode's whole-program view (dynamic mode gets pooled stacks and normal allocation).

Proof: the research report's benchmark plan (section 11) against Go, Tokio, std::thread and a C++ pool on the same machine: 1M tiny tasks, 100k idle tasks (RSS), channel ping-pong, mutex and atomic contention, parallel loops, an HTTP echo server. Results published as measured, losses included.

## 6. Known hard parts

1. `VM::run()` is re-entered for `__copy__`, destructors, comparators and library callbacks. A task blocked inside one can not be suspended by swapping VM state: the worker is pinned and the scheduler starts a spare worker.
2. VM global state (`runDepth`, hook stacks, caches, module globals) must move into the task context or become read-only. Audit before anything else.
3. Library (FFI) objects: thread-affine by default; a library declares itself thread-safe in its manifest.
4. `__copy__` hooks run when a value is copied into a task; they run in the spawning task.

## 7. Stages (not started; order to be confirmed)

0. Decide the open questions below.
1. Split the VM's state into a per-task context. No behaviour change; 0% cost target on the bench set.
2. `ylang_rt`: single-worker deterministic scheduler, then multi-worker with stealing.
3. VM: `spawn` with capture rules, join at scope exit, `Mutex`, `RwLock`, `Atomic`, `Channel`, `Task`, cancellation, `DeadlockError`.
4. Strict checker: capture rules at compile time, move on last use.
5. Native: stackful switch, same runtime, VM/native conformance tests.
6. I/O and timers in the runtime (epoll, kqueue, IOCP; timer wheel).
7. Benchmarks against C++ threads, a C++ pool, Go, Tokio (plan in the research report, section 11).

## 8. Owner answers so far (2026-12-15, discussion continues; nothing started)

- No `async` / `await`: blocking calls suspend the task.
- `spawn` is a keyword with both forms: `spawn<<captures>>: { ... }` and `spawn f(args)`.
- Move on last use is automatic: a capture that is provably the variable's last use hands over the object; otherwise it is copied (a `__copy__` hook does not run on a move).
- Several failed tasks joined at one scope exit raise one aggregate error holding every task's error.
- `Atomic` arithmetic follows Rust's naming: `add`, `sub` ... raise OverflowError; `wrapping_add`, `wrapping_sub` ... wrap.
- Globals touched by a task must be `let const` or sync types (compile error in strict, error at `spawn` in dynamic mode).
- FFI library objects are thread-affine by default; a library opts in to sharing with a flag in its manifest.
- Spelling `Mutex[T]`, `Channel[T]`, `Atomic[T]` (like `list[int]`).
- Version 1 includes `Thread.start`, task priorities, and `ymm --deterministic=SEED` as a normal run flag.

## 9. Open questions for the owner (original list; 1-7 answered above)

1. `spawn` as a keyword (`spawn<<...>>: {}` / `spawn f(x)`) or a library call (`Task.spawn(f, x)`)?
2. Block form, function form, or both?
3. Move on last use: automatic (compiler decides) or an explicit sigil?
4. Several failed tasks joined at one scope exit: first error, or an aggregate error?
5. Module globals with tasks: `let const`/sync types only, or main-task-only access for plain globals?
6. FFI libraries: thread-affine by default with an opt-in flag in the library manifest?
7. `Mutex<T>` or `Mutex[T]` (the language writes `list[int]`)?
8. Should a plain `Thread.start` exist in version 1, or only tasks?
9. Priorities: needed in version 1?
10. Is `--deterministic` a run flag of `ymm`, or only a test-runner feature?
