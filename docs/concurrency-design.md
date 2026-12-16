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

## 5.8 Discussion notes (2026-12-15/16, from the owner conversation)

### Comparison of the two input documents

Agree: library types for Thread/Mutex/RwLock/Atomic/Channel/task groups; `spawn` = lightweight task, `Thread.start` = OS thread; worker pool with local queues, work stealing and a blocking pool; ARC does not make sharing safe; values are immutable-shared, owned-and-moved, or synchronised; strict = compile-time checks, dynamic = runtime checks, FFI = explicit unsafe boundary; cooperative cancellation; near-identical benchmark plans.

Differ:

| Topic | Owner's findings doc | Research report (and this draft) |
|---|---|---|
| async/await | keywords, futures | none; blocking calls suspend the task (no colouring) |
| keywords | spawn, async, await, yield | spawn only |
| native suspension | stackless state machines / C++20 coroutines | stackful v1 (small pooled stacks, asm switch); stackless later behind the same interface; C++20 needs a standard bump |
| mutex API | `with_lock(value => ...)` | `Mutex[T]` owns data; guard is an `@` reference dying at scope exit |
| sharing model | Send/Sync-style capabilities | task-private object graphs; cross by move, freeze or sync types; `@` never crosses `spawn` |
| deadlocks | open | detected with a wait-for graph, not claimed prevented |
| roadmap order | threads, scheduler, async, safety | per-task VM state split and safety first |

Repo conflicts the report found: the VM value stack never moves (`@` points into it), so each task needs its own fixed-address stack; `VM::run()` re-enters for `__copy__`, destructors, comparators (blocking inside pins the worker); module globals and per-thread caches; `@` references are task-local by construction; native refcount policy is a compile-time type (`_S_single`), so shared frozen data needs a separate atomic pointer type.

### Memory safety: C/C++ holes and where y-- stands

| Bug in C/C++ | Go | Rust | y-- |
|---|---|---|---|
| use after free, dangling pointer | GC | borrow checker | refcounts; dead `@` raises ReferenceError |
| dangling ref into a reallocated vector | GC | borrow checker | dead-ref generation check (D104, D111) |
| double free | GC | ownership | refcounts |
| out-of-bounds | checked | checked | always checked, `--release` too |
| uninitialised memory | zero values | compile error | `let` needs a value |
| null dereference | panic | Option | `T \| None` + narrowing; runtime error in dynamic mode |
| signed overflow UB | wraps | panic debug / wrap release | OverflowError or bigint promotion |
| type confusion | mostly prevented | prevented | tagged values, no unchecked casts |
| stack overflow | stack grows | crash | RecursionError in VM and native (D104) |
| leaks | GC | Rc cycles leak | VM collects cycles; native cycle collector planned (owner 2026-12-16) |

### Threading bugs

| Bug | C/C++ | Go | Rust | y-- plan |
|---|---|---|---|---|
| data race | UB | possible (`-race` detects, slow) | compile error | impossible: only sync types or frozen values shared; strict at compile time, dynamic at `spawn` |
| logic race (check-then-act) | possible | possible | possible | possible (no language prevents it) |
| forgotten unlock | possible | `defer` | RAII | guard is an `@` ref, unlocked at scope exit |
| use after unlock | possible | possible | lifetimes | guard dead, ReferenceError |
| guard leaving its thread | possible | possible | `!Send` | guard can not be captured or stored |
| deadlock | possible | detected only when all goroutines block | possible | wait-for graph detects every cycle, even partial |
| lock-order inversion | - | - | - | debug mode records lock order, warns on first inversion (lockdep-style) |
| lost wakeup | common | channels avoid | possible | no raw condvars; Channel and `Atomic.wait/notify` |
| memory-ordering bugs | common | sync/atomic is SC | possible with Relaxed | SC only in v1 |
| busy wait | possible | preempted (1.14+) | stalls a Tokio worker | back-edge budget preemption |
| task/thread leaks | possible | common | detached tasks | joined at scope exit by default |
| cancellation corruption | pthread_cancel dangerous | manual context | drop at any `.await` | cancel only at suspension points; finally/destructors run |
| ABA, false sharing | possible | possible | possible | inside the runtime only |

Versus Go: data races prevented, not only detected; no GC pauses; but goroutine stacks are smaller and growable, ours are not. Versus Rust: same no-data-race guarantee without borrow checker, lifetimes or async colouring; costs: less sharing (no shared mutable graph without a lock; split-borrow parallelism needs a library helper) and a small runtime check at `spawn` in dynamic mode. Not guaranteed: logic races, deadlock freedom (detected), FFI internals.

### Busy waits, deadlocks, fairness

- Busy wait: a budget counter decremented at loop back-edges and calls (one decrement + branch; ~1-2% in tight loops, to measure); on zero the task yields. Go uses signal-based async preemption; Tokio has none. Plus `Atomic.wait(old)`/`notify()` (futex-backed) and a lint for empty loops polling an atomic.
- Deadlock: each blocked task records what it waits on; a cycle, or all tasks blocked, raises DeadlockError with the lines of each task and lock; lockdep-style order checking in debug mode.
- Fairness: global queue checked every 61 ticks; the run-next slot limited per round; no priorities in the first design (owner later: priorities in v1, so priority inversion must be handled - open).

### Mutexes and futexes

A futex is "sleep until this word changes" (Linux syscall). Uncontended mutex = one CAS in user space, no syscall. Our task Mutex never sleeps the OS thread: uncontended one CAS; contended: short spin, then the task goes into the mutex's intrusive wait list (no allocation) and the worker runs other tasks; unlock hands the lock to the next waiter. Futexes only park idle workers. Same idea as Go's sync.Mutex and Tokio's Mutex. On an OS `Thread` the same mutex falls back to a futex sleep (Windows `WaitOnAddress`, macOS `__ulock_wait`).

### Weight per unit (estimates to measure, not promises)

| | memory per idle unit | create | switch | notes |
|---|---|---|---|---|
| Rust std::thread / C++ thread | 2-8 MB virtual, ~8-16 KB resident | ~10-20 µs (clone) | µs (kernel) | tens of thousands max |
| Go goroutine | 2 KB stack + ~400 B g | few hundred ns | tens of ns | stacks grow by copying |
| Tokio task | future size, often hundreds of B, no stack | ~100-300 ns | return + call | smallest; async colouring |
| y-- VM task | few hundred B + one 4 KB value-stack page | target below Go | pointer swap | fixed-address stack |
| y-- native task v1 | 4-8 KB resident pooled stack | target ~Go | tens of ns (asm) | no stack copying |

Honest: idle native y-- tasks start ~2-4x a goroutine's memory (no stack copying because native `@` points into stacks); Tokio is smaller than both. Wins: non-atomic refcounts, no per-spawn allocation, no GC pauses; levers in 5.7 (non-blocking tasks on the worker stack, exact-size stacks, stackless later, per-task regions) target beating Go on memory.

### Atomics

`Atomic[int64]` and other fixed-width ints, `Atomic[bool]`, maybe `Atomic[float64]` via CAS; no `Atomic[bigint]`/`Atomic[list]` (compile error in strict, TypeError in dynamic). Native `std::atomic<T>`; VM an object holding `std::atomic<int64_t>`. Shared only through `@`. Operations `load store add sub exchange compare_exchange wait notify`; owner: `add`/`sub` raise OverflowError (CAS loop), `wrapping_add`/`wrapping_sub` wrap (single fetch_add). Sequentially consistent only in v1 (x86: plain loads, `xchg` stores; ARM: `ldar`/`stlr`); weaker orderings maybe later as a named argument.

### Move on last use

```
let data = load_big()
spawn<<data>>: { process(data) }   ~ plain capture = copy by rule
println("done")                     ~ data never read again: the object is handed over, not copied
```

Not about destructors: only one object exists; its destructor runs once when the task drops it. Observable difference: a `__copy__` hook does not run on a move. Falls back to a copy when another reference exists (`let @r = data`) or the variable is used later (including the next loop iteration). Owner: automatic.

### How close can strict native get to C, Rust, Go

Two separate parts: (1) runtime overhead (spawn, switch, channels, mutexes) - our own C++ runtime, parity with Go/Tokio realistic, better memory per task plausible, far better than pthreads for many small tasks; (2) code speed inside a task = single-thread strict native speed. Measured vs hand-written C++ at -O3 (D115, re-measured after every native merge):

| program | time | instructions | top cost |
|---|---|---|---|
| state_machine (int loop) | 1.09x | 1.60x | loop, start-up |
| particles (float loop) | 1.19x | 1.93x | loop, start-up |
| method_calls | 1.25x | 2.16x | overflow check on `self.n += k` |
| object_tree | 1.62x | 2.50x | shared_ptr count loads |
| linked_list | 2.86x | 2.98x | count load per `cur = cur.next`, recursive destructor |

Reference points: Rust ~C; Go typically 1.2-2x C. So: numeric code already C/Rust-class and faster than Go; object-heavy code behind. Fixes: refcount elision for handles that never escape, overflow-check elision on provable ranges, per-task regions. Overflow checking is y--'s safety cost; hot code can opt out with fixed-width types and `wrapping_*`.

| vs | concurrency overhead | numeric code | object-heavy (today -> target) |
|---|---|---|---|
| C + pthreads | much better for many small tasks | ~equal | 1.6-2.9x -> 1.5-2x |
| Rust std::thread / Tokio | ~equal, better memory per task | ~equal | slower -> ~1.5x |
| Go | ~equal or better, no GC pauses | faster | slower -> ~equal |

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

## 10. Design revision after review (2026-12-16)

Status: proposal, answers the external review and the open questions. Sections 1-9 stay as written; where this section disagrees, this section wins and says so. Nothing here is implemented. Citations are from memory unless marked; none was re-fetched while writing (see "Unverified" at the end).

### 10.0 The three rules everything else follows from

The reviewer is right that the ownership model is the strongest part, so the revision makes it smaller and sharper instead of adding mechanisms.

- **R1 Task-local references.** An `@` reference (a stack reference, a lock guard, a closure that captured something with `@`) is reachable only from the task that made it. It never crosses a task boundary, in either direction.
- **R2 Four crossing points, one check.** A value crosses a task boundary only at: `spawn` captures and arguments, `Channel.send`, the task's result (`join()`), and `Thread.start` arguments. At each point the value is *transferred*: frozen parts and sync objects are shared, everything else is moved or deep-copied, and anything holding a reference (R1) is refused with `TransferError`. There is no other way to reach another task's data.
- **R3 No borrows across tasks.** A task never holds a pointer into another task's stack or into a slot of its parent. It holds either its own object or a counted handle to a shared one (frozen value, sync object). So there is no lifetime question to answer: nothing can outlive what it points at.

Why sound: data races need two tasks reaching one mutable object. By R2 the only objects reachable from two tasks are frozen (never written) or sync (internally synchronised). Dangling pointers need a pointer that outlives its target. By R1 and R3 pointers into a task's stack stay inside that task, and the stack is freed only when the task has ended. This is the same shape as Swift's region isolation (SE-0414: a value passed with `sending` must be disconnected from the sender's region; https://github.com/swiftlang/swift-evolution/blob/main/proposals/0414-region-based-isolation.md, and SE-0430 for `sending`), Pony's `iso`/`val`/`tag` (unique, immutable, opaque; https://tutorial.ponylang.io/reference-capabilities/reference-capabilities.html) and Rust's `Send`/`Sync` (https://doc.rust-lang.org/nomicon/send-and-sync.html), with the difference that y-- needs no new type-level vocabulary: `let const` is `val`, sync types are the `Sync`/`tag` cases, a plain value is `iso` by copy, and `@` is `!Send` by definition.

One new error class: `TransferError` (the value cannot cross a task boundary). Strict reports the same text as a compile error; dynamic mode raises it at the crossing point.

Cost of R1-R3: no shared mutable graph without a lock; no returning references out of a task; `@`-capturing closures cannot be sent. Cheap to relax later (e.g. allow sending a closure by `@const`); expensive to tighten, so the rules start strict.

### 10.1 Critique 2: VM per-task stacks and references (critical)

**Decision.** R1 plus R3, with these consequences:

```
let x = 1
let t = spawn<<>>: { let y = 100
                     return @y }                  ~ error: a task cannot return a reference
~ TransferError: a task cannot return a reference: 'y' belongs to the task and dies with it (return the value: 'return y')

let list = [1, 2, 3]
spawn<<@list>>: { list.append(4) }                ~ error
~ TransferError: cannot capture 'list' by reference into a task: it is a list; only Mutex, RwLock, Atomic, Channel, Task or a 'let const' value can be shared (capture 'list' to give the task a copy)

let hits = Atomic(0)
spawn<<@hits>>: { hits.add(1) }                   ~ ok: shares the Atomic object, not the slot
```

- A reference into another task's stack cannot exist (R1). A reference to a local stored in a heap object exists only inside one task (closures with `@` captures use the existing heap-cell promotion from `docs/closures.md`, and the cell belongs to that task's object graph). Putting such a closure into a message, a result or a frozen value is a `TransferError`: `closure captures 'n' by reference (@n); a closure that leaves its task must capture by value or '@const' of a frozen value`.
- `spawn<<@hits>>` with a sync object is not a reference to the parent's slot: at the crossing the stack reference is dereferenced and the task receives a counted handle to the heap object (R3). The slot can die first, the object lives while any handle exists. A lock guard is an `@` reference (R1) and so cannot be captured, sent or returned; it dies at scope exit as today.
- The task's result is transferred like any message. The task is ending, so everything it owned is unshared and is moved for free; the result never aliases the dead stack.
- **Stack lifetime.** A task's value stack (VM) or machine stack (native) is released when the task body has finished and its result has been transferred. By R1 nothing outside the task points into it. The per-slot dead-reference machinery (`StackLife::kill`, ReferenceError) keeps working unchanged inside the task; it is the safety net for bugs in the VM, not a cross-task mechanism.
- **Atomic counts.** Frozen values and sync objects carry a `shared` bit in the object header; their count updates are atomic, all others stay plain (`Obj::rc` is 64-bit non-atomic today). VM cost: one predictable branch on the rc path. Gate: at most 1% on the existing benchmark set; if the gate fails, fall back to "frozen and sync objects can be captured at `spawn` only (scoped borrow, valid because tasks are joined before the owner scope ends) and cannot be sent through channels", which removes the atomics but loses reply-channel patterns. Native uses a separate pointer type for shared objects (as 5.4 says).
- **VM stack placement.** Fixed address per task, as in 5.2, but carved from large slab mappings (for example one 1 GB reserve split into 64 KB slots, committed lazily, `madvise` on release), not one `mmap` per task. One mapping per task would hit the kernel's per-process mapping limit (`vm.max_map_count`, default 65530 on Linux) long before a million tasks. The VM already has its own depth limit (owner 2026-12-03), so slots need no guard pages; the limit gives `RecursionError` against the slot size. A task that needs more than its slot gets `RecursionError`; the slot size is a run flag. If VM references turn out to be (stack id, index) pairs rather than raw pointers, growable stacks become possible later; to be checked in the VM source before stage 1.
- Native stacks: same slab idea. Guard pages cost two mappings per stack, so v1 uses a software limit (a prologue or back-edge check against a per-task stack limit, with a fixed headroom for runtime and FFI calls) and puts a guard page only on large or main-thread stacks.

Implementation: VM, the `spawn`/`send`/`join` code calls one function `transfer(Value, TaskCtx& to)` that walks the graph once (see 10.3) and rejects references; the slab allocator hands out stack slots. Native, the same function over native object headers; the stack check is emitted by strict native. Tests: (a) each error above in strict (compile) and dynamic (runtime) with the text pinned; (b) a task returns a closure over its own local by value and by `@` (ok / error); (c) stress: 100k tasks each making `@` locals and closures, all dead refs raise ReferenceError, ASan/UBSan clean on stack release; (d) a parent slot dies while a child holds an `Atomic` handle (ok).

### 10.2 Critique 1: stackful versus stackless

**Decision.** Native v1 is stackful behind a narrow `TaskContext` interface (`start`, `switch_to`, `release`). Stackless is not committed to and is not needed to meet the owner's "no async, no colouring" rule. Stackless remains a later optimisation for leaf tasks, only where strict can prove the whole suspending call chain is statically known.

Reasons: with no `async` keyword, a blocking call may sit at the bottom of any call chain, through function values, dynamic dispatch, `__copy__`/destructor hooks and FFI callbacks. A state-machine transform would have to transform every function that can reach a block, and the set cannot be bounded in a language with function values (this is the colouring problem, only hidden). Stackful needs none of that. The VM is already "stackless" in the useful sense: a VM task is data, so no choice is needed there.

Gate before the assembly is committed (a one-week prototype in `proto/`, measured, not argued): context switch under 50 ns on x86-64 and arm64; 100k tasks blocked on a channel at no more than 8 KB RSS each; 1M short tasks per second per core. If the gate fails, the fallback is the same interface backed by C++20 coroutines for strict-proven chains plus pooled stacks for the rest. Platforms: hand-written switch for x86-64 and arm64 on System V and macOS; Windows uses fibers (MSVC x64 has no inline assembly, so a separate `.asm` file is the alternative); `ucontext` is rejected (it makes a signal-mask syscall on every switch). References: Go keeps stackful goroutines with growable stacks (https://go.dev/src/runtime/proc.go); Tokio stackless futures with colouring (https://tokio.rs/blog/2019-10-scheduler); Go abandoned segmented stacks for contiguous copying in 1.3 because of hot-split cost (I recall this; not re-checked).

**Supersedes 5.7 items 2 and 3.** Exact-size stacks and segmented stacks are dropped: they fail on function values, recursion, dynamic dispatch and FFI, as the reviewer says. v1 uses one fixed pooled size class (default 16 KB virtual, committed lazily, run flag `--task-stack=`), measured first. Honest memory: 100k blocked native tasks cost about 400-800 MB at 4-8 KB resident each; one million concurrently blocked tasks is a VM target (few hundred bytes), not a native v1 target. One million short tasks, started and finished in sequence, costs only the pool.

**Supersedes 5.7 item 1 (non-blocking tasks on the worker's stack).** Dropped for v1, for a reason the draft missed: a task running as a plain call on the worker's stack cannot be preempted by the back-edge budget (it has no stack of its own to switch away from), so one long CPU-bound task would pin its worker. Re-open only for tasks that strict proves bounded. In the VM the question does not arise: the interpreter loop runs on the worker's host stack and the task's state is data. In dynamic mode nothing is provable, so there is no such optimisation; this is not "strict only by choice", it is strict only because only strict can prove anything.

**Supersedes 5.7 item 5 (per-task regions)** as a v1 item. Regions need escape handling (the result), destructor tracking, cycles and frozen data. R2 makes escape explicit at four points, which is exactly what a future region needs, so the door stays open, but the first allocator is mimalloc-style sharded size classes with a remote-free list (Leijen, Zorn, de Moura, "Mimalloc: Free List Sharding in Action", 2019, https://www.microsoft.com/en-us/research/publication/mimalloc-free-list-sharding-in-action/): each page is owned by one worker; a free from another worker pushes onto the page's atomic list and the owner collects it. Task records and stacks: per-worker magazine of at most N items, overflow returned in batches to a global depot; a stolen task is freed to the stealing worker's magazine, so no remote queue is needed for records. Region work starts only if profiling shows allocation dominating.

Tests: the same ~40 conformance programs run on VM and native; a native/VM equality check of every error text; a leak test (spawn and finish 10M tasks, RSS flat); a deep recursion inside a task raises `RecursionError` on both.

### 10.3 Critique 3: move on last use

**Decision.** A move is an optimisation of a copy, never a meaning. The meaning of a plain capture or argument across a task boundary is: *the task gets an independent deep copy, except frozen values and sync objects, which are shared*. The compiler may replace the copy by a move when it can prove that nobody else can observe the object. Because the output of the program cannot depend on that choice, the analysis can start weak and improve without changing any program, and VM and native may differ in strength.

Important detail: closures use a shallow copy for `d` and collections share elements (`[t]` shares `t`; owner rule). A shallow copy into a task would let two tasks reach the same inner list. So the crossing copy is deep (a "transfer copy"). This is a deliberate difference from the shallow `d` capture of closures, and is the soundness requirement behind R2.

The transfer walk (one function for all four crossing points), per reachable node: frozen or sync object, share (shared bit, atomic count); an `@` reference or a closure with `@` captures, `TransferError`; a node with `__copy__` or `__destruct__` in its type, always copy (run `__copy__` in the sender), never move; otherwise move the node if its count shows only its parent holds it, else clone it. A move needs the sender to give up the root, which is where "last use" enters.

**When the root may be moved (rule S, purely syntactic, both backends).** The capture is the variable's last use when all hold: (1) no later mention of the name in the enclosing scope after the `spawn` in text order, including `catch` and `finally` blocks of an enclosing `try`; (2) if the `spawn` is inside a loop, the variable is declared inside that loop body, or is assigned again before the next iteration reads it; (3) no `@` alias was ever taken of the variable (`let @r = data`, `<<@data>>` in any closure, `@data` passed on) in its scope; (4) it is a local, parameter or `let` binding, not a global, field or element. Anything else is copied. Conditional later use is covered by (1): a later mention on any path counts.

```
let data = load_big()
spawn<<data>>: { process(data) }      ~ moved: no later mention
println("done")

let big = load_big()
for i in range(0, 4) do: {
   spawn<<big>>: { process(big) }      ~ copied 4 times: big is declared outside the loop
}
```

The second program is not an error, but a strict lint says it: `note: 'big' is copied into 4 tasks (it is declared outside the loop); declare it 'let const' to share it`. In `--release` notes stay notes (warnings-as-errors applies to the existing warnings, not to this one; owner may change that). Explicit transfer syntax is not added: the rule is "relax later" in the other direction (a sigil can still be added if the lint proves too noisy).

**Observable differences and how they are removed.** `__copy__` and `__destruct__` would be observable (hook runs once or twice; destructor prints). So types with either hook are never moved. This **supersedes section 8 line 3 and 5.8 "Move on last use"**, which said the `__copy__` hook does not run on a move; owner to confirm (10.10 (a)). Everything else is unobservable: object identity is not visible across tasks, and a move of an object whose count shows a single holder is indistinguishable from a copy followed by freeing the original at scope exit.

Exception paths: the move happens after `spawn` has validated and built the task, and `spawn` cannot fail after that point, so there is no half-moved state; a variable used in a handler is excluded by (1).

Cost: the walk is the copy cost anyway; for a moved graph it allocates nothing. Dynamic mode runs the same walk (the check for references and the copy share one pass), so the "one walk at `spawn`" claim of section 4 stays true.

Tests: a table-driven program set with expected "moved/copied" counters exposed by a debug flag (`ymm --trace-transfer`), plus the output-equality property: every program must print the same with moves forced off (`--no-move`) as with moves on; run both modes in CI, which is the proof that a move is unobservable. Cases: alias `let @r = data`; conditional later use; loop; use in `catch`; `__copy__` type; shared inner list `[t]` with `t` still live (inner node cloned, not moved).

### 10.4 Critique 4: deadlock detection

**Decision (supersedes 5.6 and the 5.8 line "wait-for graph detects every cycle").** Two sound cases, and nothing else is promised.

1. **Cycle among runtime-managed waits with a known holder.** Edges: task waits for a `Mutex`/`RwLock` whose holder is known; task waits in `join()` for a task (including the implicit join at scope exit). Each task waits for at most one thing, so the graph is a chain; the check runs when a task is about to block, by following holders (RwLock readers: all holders) and raising in the task that would close the cycle. Cost: proportional to the chain length, no cost for the uncontended path.
2. **Quiescence.** Every live task is blocked on a runtime-managed wait (channel, lock or join) and the runtime has no possible external waker: no timer, no pending I/O, no live `Thread`, no blocking-pool job, no FFI object that may call back, no signal handler registered. Then nothing can ever run, which is what Go reports as "all goroutines are asleep" (https://go.dev/src/runtime/proc.go, `checkdead`). If any external source exists, no error is raised.

Channels have no owner, so a channel wait contributes no edge in case 1; a cycle through channels is caught only by case 2 when it is global. Polling loops, conditions that never become true, FFI and external I/O are never reported as deadlocks.

```
~ error text, one line per link
DeadlockError: task 'worker' (line 12) waits for lock 'a' held by task 'main' (line 20),
               which waits to join task 'worker'
DeadlockError: all tasks are blocked and no timer, I/O or thread can wake them:
               main (line 8) in Channel.recv; worker 2 (line 15) in Channel.send
```

Separate, optional, never an error: `--diagnose-waits=SECONDS` prints a warning with the same task listing for any wait longer than SECONDS; `ymm --dump-tasks` (and SIGQUIT on Linux/macOS) prints every task's wait and line. Debug builds record lock order and warn on the first inversion (lockdep style); a warning, not an error.

Priority: medium, as the reviewer says. It is stage 2 work only because the single-worker runtime needs case 2 to avoid hanging tests. Tests: two-lock cycle, join cycle, channel ping-pong with nobody sending (case 2 error), same program with a pending `sleep` (no error), same with a live `Thread` (no error), FFI object with callbacks registered (no error), 1000-task chain (error raised once, in one task, others unaffected).

### 10.5 Critique 5: performance claims

**Decision.** Section 5.7 is a list of hypotheses. Each item is labelled below and gets a pass/fail gate; no performance sentence appears in user documentation until its gate has run.

| 5.7 item | v1 status | gate or reason |
|---|---|---|
| 1 non-blocking on worker stack | dropped | cannot be preempted (10.2) |
| 2 exact-size / segmented stacks | dropped | breaks on function values, recursion, FFI |
| 3 stackless later | open, leaf tasks only | only after the stackful numbers exist |
| 4 VM task is data | v1 | memory per idle VM task measured |
| 5 per-task regions | later | after profiling; R2 keeps it possible |
| 6 no allocation per spawn | v1, reworded | per-worker magazines + global depot; a stolen task's record goes to the thief's magazine; flat RSS after 10M spawns |
| 7 non-atomic refcounts | v1 | only valid with R2; shared bit as in 10.1; TSan clean |
| 8 inline join | v1 | an unstarted child may run on the parent's stack at join; measured against queue + switch |
| 9 lazy `Task.each` | v1 (10.8) | a million items cost O(workers x log n) splits |
| 10 direct hand-off on channels | v1 | ping-pong latency |
| 11 back-edge budget | v1 | measured cost per loop (claim of 1-2% not yet measured) |
| 12 io_uring | later | epoll/kqueue/IOCP first; stage 6 |
| 13 false-sharing padding, timer wheel, pinning | v1, cheap | no gate |

"No allocation per spawn" means no *malloc* per spawn in steady state; memory is still proportional to the number of outstanding tasks (record + stack). The honest comparison table of 5.8 (weight per unit) stands. The research report's benchmark plan (section 11) is the gate; results are published including losses. Claims about beating Go or Tokio are removed from the goals until measured.

### 10.6 Open question: task priorities

**Decision.** Three named levels `low`, `normal`, `high` (default `normal`; a child inherits its parent's level). Syntax: `spawn<<...>> at high: { ... }` and `spawn work(5) at low`. A priority orders *runnable* tasks only; it never interrupts a running task beyond the normal budget yield. Each worker keeps three queues; it takes high before normal before low, except that every 61st scheduling tick takes from the lowest non-empty queue, so nothing starves (the same tick that checks the global queue in 5.1).

**Priority inversion.** A `high` task waiting on a lock held by a `low` task would wait behind everything. Rule: priority inheritance on `Mutex`, `RwLock` (write holder, and read holders) and `join`: while a task waits on a holder, the holder runs at the waiter's level (the boost ends at unlock or when the joined task ends). A boosted task that is already queued is queued again at the higher level with a stale-entry flag that the dequeue skips. Channels have no holder, so there is no inheritance and the inversion through a channel is documented, not solved. Reference: Sha, Rajkumar, Lehoczky, "Priority Inheritance Protocols", 1990 (from memory; the Mars Pathfinder case is the standard example).

Why three levels and no numbers: numbers invite tuning wars and make inversion analysis harder; three levels are enough for "UI/latency", "work", "background". Relax later to more levels is trivial. Cost: three queues per worker and an owner field in the lock. Tests (deterministic mode): high runs before low when both are runnable; low still runs under a stream of high (aging); inheritance case: low holds a lock, high blocks, medium would otherwise run first; verify holder runs first.

### 10.7 Open question: cancellation

**Decision.** `CancelledError` is catchable but it is not a subclass of `Error`: `catch Error as e` does not see it, only `catch CancelledError` and `finally` do (Python's `BaseException` choice for `asyncio.CancelledError`; Kotlin makes `CancellationException` an ordinary exception that must be rethrown and is widely swallowed by `catch (e: Exception)`, which is the failure we avoid; https://kotlinlang.org/docs/cancellation-and-timeouts.html). Cancellation is *level-triggered and sticky*, as in Trio (https://trio.readthedocs.io/en/stable/reference-core.html#cancellation-and-timeouts): after `t.cancel()`, every suspension point and every back-edge check of `t` raises `CancelledError` again, even after a handler caught it. So catching it cannot make a task unstoppable at its next wait or loop iteration.

Two rules make cleanup work and keep the stop reliable:

- Inside the cleanup code of a cancellation (a `finally` block, a destructor, or the body of `catch CancelledError`, while unwinding because of it) cancellation is off, so cleanup may do blocking I/O and send on channels. It is on again afterwards.
- A task that swallows `CancelledError` and goes on to a loop that does no suspension and no back-edge check cannot exist (every loop has a back-edge check), so the remaining unreliable case is `catch CancelledError` in a loop around code that handles it by looping: `while true do: { try: { ... } catch CancelledError do: { } }`. Strict gives a lint (an error under `--release`, which is the owner's warnings-are-errors rule): `CancelledError is caught and not raised again; the task cannot be stopped`. There is no forced kill.

Cancel scope: when a scope exits by an error (or by `return`/`break` past unjoined tasks), the tasks still running in it are cancelled before they are joined; a scope that exits normally joins them without cancelling. This is the structured-concurrency rule (Trio nurseries, Java `StructuredTaskScope`, JEP 453 https://openjdk.org/jeps/453, Nathaniel J. Smith, "Notes on structured concurrency", https://vorpus.org/blog/notes-on-structured-concurrency-or-go-statement-considered-harmful/). Cancellation propagates to children: cancelling a task cancels the tasks it started. `join()` of a task that ended by cancellation raises `CancelledError` in the joiner only if the joiner is itself cancelled; otherwise the result is `TaskCancelled` as the aggregated error entry (owner choice 10.10 (c)). Timeouts are the same mechanism: `t.cancel_after(2.5)`, and a `Channel.recv(timeout: 1.0)` form raising `TimeoutError`.

A task blocked inside a pinned `VM::run()` re-entry (6.1) receives the cancellation when that call returns; a task inside FFI receives it after the FFI call returns (documented).

Tests: cancel while blocked on each blocking call; cancel a compute loop; handler that swallows then waits again (raises again); `finally` that does a blocking `send` while cancelled (works); scope exit by error cancels siblings; the lint fires on the looping handler.

### 10.8 Open question: `select`, and `Task.each`

**`select`.**

```
select: {
   when jobs.recv() as job: { handle(job) }          ~ a receive
   when results.send(done_value): { count += 1 }      ~ a send
   after 2.5: { println("idle") }                     ~ timeout in seconds
   else: { println("nothing ready") }                 ~ non-blocking; cannot be combined with 'after'
}
```

Semantics: (1) the channel expressions and the values to send are evaluated once, in text order, before anything blocks; (2) if several cases are ready one is chosen uniformly at random (Go: https://go.dev/src/runtime/select.go; in `--deterministic` the seeded generator chooses); (3) the transfer (move or copy) of a value to send happens only for the chosen case, so an unchosen send does not consume its value; (4) with `else`, `select` never blocks; with `after`, it raises nothing and runs the timeout body; with neither, it blocks until a case is ready; (5) a receive on a closed and empty channel is "ready" and raises `ClosedError` (the same as a plain `recv`), a send on a closed channel is ready and raises `ClosedError`; (6) `select` with no cases is a syntax error, with `else` only is a plain block. Choosing `when` for the case keyword avoids reusing `case`, which y-- may want for a `match`.

Implementation: one waiter node per case, linked into each channel's wait list, plus one shared state word per `select`; the first channel to fire claims it with a compare-and-swap, the others are unlinked on wake. With several workers, channels are locked in a fixed order (by address, as Go's `selectgo` does) while the waiters are enqueued. A VM `select` is one instruction taking a case table. Native emits the same table. Tests: fairness over 10k selects (no case starved), closed channel, send-not-consumed, timeout, `else`, two tasks selecting on each other's channels (no lost wakeup, TSan clean).

**`Task.each`, `Task.map`, `Task.fold`.** The body is a lambda, so the capture list is the task boundary, as for `spawn`:

```
let const weights = load_weights()
let total = Task.fold(items, 0,
   define lambda function<<@const weights>>(acc: int, x: int) -> int: { return acc + x * weights[0] },
   define lambda function<<>>(a: int, b: int) -> int: { return a + b })
let squares = Task.map(items, define lambda function<<>>(x: int) -> int: { return x * x })
Task.each(items, define lambda function<<@hits>>(x: int): { hits.add(x) })
```

Rules: the caller is blocked inside the call, so the call is itself a join point (structured). `items` is loaned read-only to the helper tasks for the duration; the element is given to the lambda as `@const` (a read-only loan, valid because the caller cannot run meanwhile), so the lambda cannot write elements; results come back through `map` (a new list, collected in order) or `fold` (the combine function must be associative; the grouping is by the runtime, the result order of elements is kept). In-place update of elements (`each_mut`) is not in v1: two elements may alias one object (`[t]` shares `t`), so disjoint ranges do not imply disjoint data; relax later for lists whose elements are scalars or are all uniquely held (checked at the call). An error in the lambda cancels the remaining chunks and is raised from the call (aggregate if several fail).

Implementation (lazy binary splitting; Cilk-5, Frigo, Leiserson, Randall, PLDI 1998; Rayon https://github.com/rayon-rs/rayon/blob/main/FAQ.md): the calling task runs the range from the low end; its worker publishes the remaining range in a splittable slot and checks a "split wanted" flag every K elements (K adapts so the check costs under 1%); an idle worker sets the flag on a victim with a published range and takes the upper half by compare-and-swap. A million items on 8 workers cost a few dozen splits. The VM runs the same code in the instruction loop of the helper task. Tests: sum of 10M (equal to the serial sum), splits counter bounded, exception in the middle, `map` order, a lambda trying to write an element (error), `--deterministic` gives the same result.

### 10.9 Staged plan (supersedes section 7)

Layering as the reviewer asks: semantics, then a minimal single-worker runtime, then multi-worker, then native, then optimisations. Each stage ends with its test set green and no behaviour change for programs that do not use `spawn`.

- **Stage 0, semantics freeze.** Owner decides 10.10. Write the conformance suite as `.ymm` + `.expected` files before any runtime exists: capture table, the six `TransferError` cases, move/copy equality (`--no-move`), cancellation, `select`, deadlock texts, `Task.each`. They fail first.
- **Stage 1, VM state split.** Move `runDepth`, hook stacks, caches, current exception state and the value stack into a `TaskCtx`; audit module globals (frozen or main-task only); mark re-entrant `run()` sites (copy, destruct, comparators). Check how references are represented (pointer or index). No behaviour change, bench within noise.
- **Stage 2, single-worker VM runtime.** `spawn` (both forms), scope-exit join, aggregate errors, `Task`, `Channel`, `Mutex`, `RwLock`, `Atomic` (all trivially race-free with one worker, so correctness is semantic), the transfer walk and `TransferError` in dynamic mode, cancellation, `select`, deadlock cases 1 and 2, `--deterministic=SEED` (this is the normal scheduler with a seeded choice), many-seed test runs. Priorities and inheritance here too, since they are queue logic.
- **Stage 3, strict checker.** Capture and crossing rules at compile time with the same texts; rule S and the lints; `TransferError` for closures. Dynamic checks remain as the fallback for what strict cannot see.
- **Stage 4, multi-worker VM.** Shared bit and atomic counts, stealing, parking, magazines and the remote-free lists, `Thread.start`, blocking pool, timers; `Task.each` with lazy splitting. Gate: TSan clean on the conformance suite with 1..16 workers, a schedule fuzzer on the runtime's own atomics (Rust's Loom is the model for this kind of exhaustive testing of the runtime internals, https://github.com/tokio-rs/loom; a C++ equivalent is TSan plus a fuzzing scheduler), refcount-overhead gate of 10.1.
- **Stage 5, native.** First the `proto/` gate of 10.2 (switch cost, RSS per task); then stackful tasks on the same runtime; VM/native conformance run on every test.
- **Stage 6, I/O.** epoll, kqueue, IOCP; io_uring only if the numbers justify it.
- **Stage 7, benchmarks and optimisations.** The plan of the research report; optimisations (regions, inline join tuning, stackless leaves, refcount elision) only for measured losses.

### 10.10 What remains for the owner

(a) **Hooked types are never moved** (`__copy__`/`__destruct__`): contradicts section 8, "a `__copy__` hook does not run on a move". Recommendation: yes, accept; it makes moves unobservable and testable with `--no-move`.
(b) **Transfer copy is deep**, unlike the shallow `d` closure capture. Required by "collections share elements". Recommendation: accept; no alternative is sound.
(c) **`join()` of a cancelled task**: recommendation is an entry `CancelledError` in the aggregate error when the parent was not itself cancelled, none when it was. Alternative: join returns `None`.
(d) **Does an uncaught failure in one task cancel its siblings immediately**, or only when the parent scope unwinds (10.7)? Recommendation: only on scope unwind (smaller surprise; Trio and `StructuredTaskScope.ShutdownOnFailure` cancel at once, so an opt-in `spawn_group(on_failure: cancel)` can come later).
(e) **Atomic shared bit versus scoped borrow** for frozen and sync objects (10.1). Recommendation: shared bit, with the 1% gate and the fallback.
(f) **Priority syntax** `spawn<<...>> at high: {}`: recommendation as written; the alternative is a named argument.
(g) **Note-level lint for copies into loops** not an error even in `--release`. Recommendation: note only.
(h) **`select` keywords** `when`, `after`, `else`. Recommendation as written.

### 10.11 Unverified

Not re-fetched while writing, cited from memory: all URLs and details of SE-0414/SE-0430, Pony capabilities, Go `proc.go`/`select.go` behaviour (`checkdead`, address-ordered locking), Go 1.3 stack change, Tokio scheduler blog, Loom, Rayon FAQ, Cilk-5, JEP 453 status, Trio cancellation semantics, Kotlin cancellation docs, mimalloc paper, Sha et al. 1990. Local facts not verified in the VM source: whether VM references are raw pointers or (id, index); whether `@const` is deep read-only through containers; whether freezing rejects closures with `@` captures; whether `Error` is a root class that a separate `CancelledError` root can sit beside; default `vm.max_map_count` (65530) and its interaction with guard pages. All performance numbers (50 ns, 8 KB, 1%, 61 ticks) are targets, not measurements.

Fact-check after the revision (language session, 2026-12-16): `vm.max_map_count` on the dev machine (Arch) is 1048576, not the 65530 upstream default - the slab plan still stands for portability. In the VM every error class descends from `Error` ("the root of every error", `src/errors.cpp`), so a `CancelledError` "outside `Error`" needs a new root (or a flag that `catch Error` skips it); decide with 10.10 (c).

Owner answers to 10.10 (2026-12-16): (a) hooked types are never moved - accepted; (b) a task-boundary transfer is a deep copy (or move) - accepted; (c)+(d) as proposed (join of a cancelled task adds CancelledError to the aggregate unless the parent was cancelled; siblings cancelled when the parent scope unwinds); (e) a `shared` bit with atomic counts for frozen and sync objects, gate under 1% overhead, fallback scoped borrows; (f) priority syntax `spawn<<...>> at high: {}` / `spawn at high f(x)`; (g) copy-in-loop lint is a note only, never an error under `--release`; (h) `select` with `when` / `after` / `else`; CancelledError goes under a new root beside `Error` (so `catch Error` does not catch it; catchable by name; sticky). Still design only - not started.

Owner answers (2026-12-16, later): concurrency implementation does NOT start yet (design and discussion continue); the native stackful-switch prototype runs early as a side task in `proto/` (no language change); an opt-in fail-fast group (`spawn_group(on_failure: cancel)`, siblings cancelled at the first failure) is in v1; the swallowed-CancelledError lint is a normal warning (an error under `--release`).

## 11. Prototype results: stackful task switching (2026-12-17)

Standalone prototype on local branch `proto/taskswitch` (commit `a836b57c`, folder `proto/taskswitch/`: `task.hpp`, `sched.hpp`, `bench.cpp`, `coro.cpp`, `switch_x86_64.S`, `switch_arm64.S`, README with method). No language change. Machine: i7-10750H 2.60 GHz, 6 cores / 12 threads. Caveat: the machine was loaded during every run (load average 2.6-4.1; other agents were building), single-core rows pinned with `taskset`, best of 3. Re-measure on an idle machine before quoting numbers outside this doc.

| measure | hand asm | ucontext | Boost fcontext | C++20 coroutine |
|---|---|---|---|---|
| switch round trip A->B->A | **16.2 ns** (74 user cycles) | 304 ns | 90 ns (inconsistent, see README) | 2.0 ns resume+suspend, 2.4 ns symmetric |
| yield pair through a simple scheduler | 37 ns | 622 ns | 186 ns (inconsistent) | - |
| RSS per blocked task, 100k tasks | **4,114 B** | 4,114 B | 4,114 B | 57 B |
| RSS per blocked task, 1M tasks | 4,113 B (~4.1 GB total) | 4,113 B | 4,113 B | 56 B |
| short tasks per second per core (simple scheduler) | **17.8 M** | 1.7 M | 23.3 M | 46.5 M |
| short tasks/s, multi-worker rig, 1 / 4 / 12 workers | 6.5 / 5.2 / 4.2 M | 1.5 / 3.1 / 2.0 M | 5.1 / 4.8 / 3.9 M | - |
| cross-worker ping-pong, 1 / 2 workers, ns per round | 76 / 649 | 703 / 1178 | 115 / 637 | - |

Gates of 10.2: switch under 50 ns - **pass** (16 ns; 37 ns through a scheduler yield pair); 100k blocked tasks at 8 KB or less each - **pass** (4.1 KB = one page; 100k tasks = 411 MB, which replaces the 400-800 MB estimate in 10.2); 1M short tasks per second per core - **pass** (17.8 M simple, 6.5 M multi-worker). ASan + UBSan (with `__sanitizer_start_switch_fiber`/`finish_switch_fiber` annotations, 64 KB slots): clean. Not a gate: all-core throughput of the rig is weak (12 workers slower than 1) because the rig spawns from few tasks into one shared pool lock and global queue; it says nothing about a tuned scheduler.

Decision input: keep native v1 **stackful with the hand-written switch** (Boost.Context adds a dependency and measured no better; `ucontext` is about 19x slower to switch and 10x lower in throughput - rejected as 10.2 said). C++20 coroutines are about 8x faster to switch and 70x smaller per task: they stay the later optimisation for leaf tasks (10.5 item 3), not the v1 base.

Traps found (all must be handled by the real runtime):
1. Transparent huge pages: with THP `always`, a task stack cost 16.8 KB RSS until the slab used `MADV_NOHUGEPAGE`.
2. Thread-local storage across migration: GCC treats the TLS address as constant and caches it across a switch, so a task moved to another worker used its old worker's queue (lost tasks, hang). Fix: an empty `asm volatile` with a memory clobber in the TLS accessor (or never read TLS across a possible switch).
3. Stack headroom: the software stack limit needs at least 4 KB headroom; at 2 KB glibc's lazy PLT resolver ran off the slot.
4. `madvise` on every stack release cost about 15x throughput; the pool now releases memory only for free slots beyond 4,096.
5. A C++ `throw` from the stack check does not fit in the headroom: native `RecursionError` from the task stack check must be an error return or a jump to a handler on another stack, not a throw at the check site.
6. Page granularity: 4 KB resident is the floor per task, so the 8 KB target holds only for tasks that touch at most one more page.

Untested: arm64 (`switch_arm64.S` assembles, never ran), Windows fibers / MSVC `.asm`, macOS, an idle machine; Boost rows contradict each other (cause not found). Next prototype work, if wanted: per-worker slot ownership with remote-free and a tuned multi-worker scheduler before any all-core claim.
