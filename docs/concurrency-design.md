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

## 12. Semantics review, round 2 (2026-12-17)

Status: proposal answering the second review (A deterministic replay, B refcount memory model, C cleanup that blocks, D priority inheritance, E the `Task.each` loan) plus task completion, which sections 3-10 never pinned down. Nothing is implemented. Sections 1-11 stay as written; 12.8 lists exactly what this section supersedes. The owner decisions of sections 8 and 10.10 are not reopened. The reviewer's verdict (strong model, scheduler scalability and performance versus Go/Tokio unproven) is accepted: no claim here is a performance claim, and the work-stealing scheduler is not tuned until the stage-0 tests below exist.

Verified in the source this round (file:line, branch `feature-transpiler`):
- `Value` (`include/ylang/objects.hpp:39`) is 32 bytes with `bool isConst` (line 41) and `std::shared_ptr<HeapObject> ref` (line 55). So VM refcounts are `std::shared_ptr` control-block counts, not an intrusive field.
- `@local` in the VM is **not a raw pointer**: `StackRefObject` (`objects.hpp:732`) holds `weak_ptr<StackLife>`, a slot index and a generation, and `get_ptr()` resolves `(*life->stack)[index]` and returns `deadRefTarget()` if the generation changed. `ListRefObject` (`objects.hpp:698`) is `(weak_ptr<ListObject>, index, gen)`. `StackLife` is one per `VM` (`include/ylang/vm.hpp:33`). The value stack is still never reallocated (`vm.hpp:49`, `reserve`; `stackLimit` comment "references point into it") because `StackRefObject::get_ptr` returns a `Value*` that callers hold across instructions. So references are (stack id, index) pairs, and a task could in principle get a growable stack later, but v1 keeps the fixed reserve. Section 10.1's "to be checked" is answered. A `StackLife` per task is the natural shape: each task's `TaskCtx` owns one, and a reference made in task A holds a `weak_ptr` to A's `StackLife`; it cannot be dereferenced from B only because R1 forbids carrying it there (the check is the transfer walk), not because the representation prevents it. The runtime must therefore never resolve a `StackRefObject` against the current task's stack: it resolves through its own `life`, which makes an escaped reference a dead reference rather than memory corruption, but it would still be a data race on the slot. R1 stays the rule.
- `const` is **not** a property of the heap object. It is a flag on the `Value` (`isConst`, `objects.hpp:41`) that is propagated along the access path: indexing a const list marks the element const (`src/vm.cpp:4334`, "an element of a const value is const"), a method call on a const receiver is refused by `XCtx::mut()` (`src/methods_ext.cpp:116-118`, `ConstError`), and strict refuses the same writes at compile time (`src/strict_calls.cpp:665`, `src/strict_expr.cpp:369`). Another, non-const `Value` that points at the same heap object can still write it. So "deep read-only through containers" holds along one access path and does not hold for the object. This matters for B and E: sharing between tasks cannot rest on the flag.
- Every error descends from `Error` (`src/errors.cpp:6` root `{"Error","",-1000000,"the root of every error"}`; `errorTypeMatches`, `src/errors.cpp:54`, returns true for `catch Error` for every type). `ConstError` is `RuntimeError`'s child (`include/ylang/errors.hpp:98`). There is no `AggregateError` class in `errors.hpp` yet: it is a new class. `CancelledError` needs its own root as the owner decided; `errorTypeMatches` needs one extra rule (`catch Error` does not match the cancel root).
- Strict native refcount: `Obj::rc` is `unsigned long long`, non-atomic, "Single-threaded like `sp`" (`include/ylang/strict_rt.hpp:69-70`, `1172-1173`); handles are `ys::op<T>` with `op_inc`/`op_dec` (`strict_rt.hpp:71-73`, `1184`).
- **New finding, VM cycle collector:** every `HeapObject` links itself into one process-wide intrusive list at construction (`gc_head`, `objects.hpp:143`; constructors `objects.hpp:156-181`), walked by the collector (`src/vm_ops.cpp:163`, `421`). It is neither thread-safe nor per-task. See 12.2 (VM).
- **New finding, hidden mutation in "immutable" objects:** `FunctionObject` fields `isCtor` and `plainCall` are set lazily at run time (`objects.hpp:1369-1370`) and it holds a call cache (`breakCycles` moves `cache`, `singleArgCache`). A frozen function shared by two workers would race on them. See 12.2.

### 12.1 A. What `--deterministic=SEED` promises (supersedes the claim in 5.5)

**Rule.** `ymm --deterministic=SEED` runs one worker. Every *synchronisation operation* (any `Atomic`, `Mutex`, `RwLock`, `Channel`, `Task`, `select`, `Thread` operation, `yield()`, `sleep`) is a scheduling point: before it executes, the seeded generator may switch to another runnable task (default probability 1/4, `--deterministic=SEED,switch=P` changes it; blocking operations are scheduling points as before; loop back-edge budget yields are counted in back-edges, not in time). Same program, same input, same seed, same build gives the same schedule and the same output. `ymm --deterministic=SEED1..SEED2` runs the range and stops at the first failing seed, printing it.

```
let counter = Atomic(0)
let t1 = spawn<<@counter>>: { let x = counter.load()
                              counter.store(x + 1) }
let t2 = spawn<<@counter>>: { let x = counter.load()
                              counter.store(x + 1) }
t1.join()
t2.join()
println(counter.load())      ~ 2 or 1; 1 when both loads run before either store
```

Because `load` and `store` are both scheduling points, some seed switches between them and prints 1, and that seed prints 1 every time. With the old wording ("one worker, a seeded choice among runnable tasks") a task ran from one blocking call to the next without interruption, and this program printed 2 for every seed: the reviewer's point is right.

**Why this is the right granularity, and the exact claim.** By R2 the only state two tasks can both reach is sync objects, and every access to one is a sync operation. Task-local data cannot race (R1, R3). So every observable program behaviour is determined by the order of sync operations plus the inputs (time, I/O, random, FFI). With all user-visible atomics sequentially consistent (3.3), a schedule at sync-operation granularity is a complete description of a run. Therefore:

- *Will promise:* every behaviour that can occur on any number of workers as an interleaving of sync operations can occur under some seed, and any failing seed replays exactly. Bugs of the load-then-store kind, lost wakeups, lock-order and join-order bugs, wrong channel protocols and `select` races are in scope.
- *Will not promise:* (1) that a given seed range hits a given bug: this is randomised search, not exhaustive search; (2) behaviours that depend on wall-clock time (timers, timeouts: under `--deterministic` a virtual clock advances only when every task is blocked, so timing races between a real timer and real work are not explored); (3) real I/O ordering, signals, FFI and threads started by libraries; `Thread.start` runs as a task in this mode and its OS-thread-specific behaviour is not tested; (4) memory-model effects inside the runtime itself (a bug in the runtime's own atomics, a missing fence): only TSan, loom-style tests and the stage-4 gates find those; (5) reproducing a failure seen on a real multi-worker run unless it also fails on some seed.
- *Documentation text:* "`--deterministic` finds and replays interleaving bugs at the level of the language's synchronisation operations. It is a test tool, not a proof."

**What multi-worker reproducibility would need (after v1, not committed):** a *record* mode that logs, per sync object, the total order of operations (which task did operation k on object o) plus every nondeterministic input (clock reads, random, I/O results); a *replay* mode that runs the program and makes each operation wait until the log says it is its turn. This is order-recording (a per-object log, enough because all sharing goes through sync objects) and needs instrumentation in every sync operation but nothing in plain code. A general alternative is controlled execution of the whole process: rr (https://rr-project.org/, fetched) records a process tree and replays instruction-exact, but "emulates a single-core machine" so a parallel program is serialised while recording, and its chaos mode (listed there "to make intermittent bugs more reproducible", mechanism not described on the page) only biases the schedule. Systematic exploration is CHESS (Musuvathi, Qadeer, Ball et al., OSDI 2008; https://www.usenix.org/legacy/event/osdi08/tech/full_papers/musuvathi/musuvathi_html/index.html, found by search, abstract level only): it takes control of thread scheduling, explores interleavings with a bound on preemptions and partial-order reduction, and replays a failing one deterministically; that is the model for a later exhaustive mode `--deterministic=explore,preemptions=2` over y--'s single-worker scheduler (cheap here because y-- controls the scheduler). For the runtime's own atomics, loom (https://github.com/tokio-rs/loom, fetched) "runs a test many times, permuting the possible concurrent executions of that test under the C11 memory model" but "currently does not implement the full C11 memory model" and treats SeqCst as AcqRel, so it can both miss bugs and raise false alarms. The Go race detector (https://go.dev/doc/articles/race_detector, fetched) reports only data races ("two goroutines access the same variable concurrently and at least one of the accesses is a write"), only on code that actually runs, at 5-10x memory and 2-20x time; ThreadSanitizer (https://clang.llvm.org/docs/ThreadSanitizer.html, fetched) "detects data races", about 5x-15x slowdown. Neither reports a check-then-act sequence of correct atomic operations, which is exactly the reviewer's counter example; y-- has no plain-data races to report in user code, so its tool for logic races is the schedule search above.

Cost: one branch per sync operation when the flag is off (the scheduler hook is a no-op pointer test); nothing in plain code. Implementation: VM and native share the runtime scheduler, so the hook is in the runtime, not in either backend. Tests: the example above finds `1` within 100 seeds and the failing seed reproduces `1` 1000 times; the same seed twice gives byte-identical output including task interleaving of `println`; a lost-wakeup program (condition without a lock) fails on some seed; a program with a real timer and `--deterministic` finishes without sleeping (virtual clock); a seed range stops at the first failure and prints the seed.

### 12.2 B. Refcount and sharing memory model

**Terms.** A *local* object is reachable from one task only (R1-R3 make this the default for everything). A *shared* object is reachable from several tasks and is exactly one of: a sync object, or a node of a *frozen graph*. Handles to shared objects are counted with atomic operations; handles to local objects are counted without. There is no third kind.

**Rule B1, which objects are shared.** Only (a) sync objects (`Mutex`, `RwLock`, `Atomic`, `Channel`, `Task`), flagged at construction, and (b) nodes of a frozen graph, flagged by one *freeze* step. A frozen graph is built from `let const` values that are crossed or loaned (spawn capture `@const x`, `Task.each` items, a message that is already frozen). Nothing else is ever shared.

**Rule B2, the transition protocol (answers "what if an object becomes shared while another thread accesses it").** A local object never changes into a shared one in place while anybody else could see it, and "while another thread accesses it" cannot happen, for two reasons. First, R2: no other task has a path to a local object, so nobody else can be accessing it. Second, freezing is done by the owning task, between two of its own operations, in one of two ways:
1. *Freeze in place*, only when the freezer holds the sole handle (count is 1: the value is a fresh temporary, as in `let const t = build()`). No other handle exists, in this task or elsewhere, so no one can write it afterwards.
2. *Freeze-copy* otherwise: the walk makes a private deep copy (with a memo, so sharing and cycles inside the graph are kept) and freezes the copy. The original stays local and mutable. The old `let const`-flag alias of the original is unaffected.
In both cases every node's `shared` flag and count are written first, and the graph is then *published* by a release operation that the runtime performs anyway (a queue push in `spawn`, a channel send, a task-record store). The receiver gets its pointer through the matching acquire, so every initialising write happens before every read. The `shared` flag is therefore written once, before publication, and only read after acquiring a handle: it needs no atomic of its own.

**Rule B3, never cleared.** A shared object stays shared until destroyed. Un-sharing (count back to 1) would need every handle holder to agree and saves nothing.

**Rule B4, nested objects.** Each node of a frozen graph is flagged and counted individually; a parent holds counted handles to its children with the same atomic operations. A single graph-level count was rejected: an interior handle (`let a = big.items[3]`) would need a back-pointer to the root to keep it alive. Destruction of a deep graph uses the existing iterative destroy (8,000,000-long chain, `docs/memory-safety.md`), now releasing children with the atomic decrement.

**Rule B5, the initial count.** Set before publication with a plain store: for each node, the number of in-graph edges to it plus 1 for the freezer's own handle (the freezer's handle is the one it then hands to the receiver, so crossing never needs an extra increment). A sender that keeps its handle (`@const x` capture while `x` stays alive) takes one more with `fetch_add(1, relaxed)` before publishing.

**Rule B6, the protocol (C++ memory orders, the same as `std::shared_ptr`, Boost `intrusive_ptr` and Rust `Arc`):**

```
inc(o):  if (!o->shared) { o->rc = o->rc + 1; }                  // local: non-atomic, no lock prefix
         else            { o->rc.fetch_add(1, std::memory_order_relaxed); }
dec(o):  if (!o->shared) { if (--o->rc == 0) destroy(o); return; }
         if (o->rc.fetch_sub(1, std::memory_order_release) == 1) {
             std::atomic_thread_fence(std::memory_order_acquire);
             destroy(o);                                          // exactly one thread gets here
         }
```

Why each order. *Increment relaxed:* the caller already holds a handle, so the count is at least 1 and the object cannot die under it, and an increment publishes no data. Rust's nomicon `Arc::clone` (https://doc.rust-lang.org/nomicon/arc-mutex/arc-clone.html, fetched): "Using a relaxed ordering is alright here as we don't need any atomic synchronization here as we're not modifying or accessing the inner data." *Decrement release, acquire fence before destroy:* all uses of the object by this thread happen before its decrement (release); the thread that sees the count go from 1 to 0 acquires, so all uses by all other threads happen before the destroy. The nomicon `Drop` (https://doc.rust-lang.org/nomicon/arc-mutex/arc-drop.html, fetched) is `if inner.rc.fetch_sub(1, Ordering::Release) != 1 { return; }`, then `atomic::fence(Ordering::Acquire)`, then free, with the comment "This fence is needed to prevent reordering of the use and deletion of the data", and quotes Boost: "any possible access to the object in one thread (through an existing reference) to happen before deleting the object in a different thread. This is achieved by a 'release' operation after dropping a reference ... and an 'acquire' operation before deleting the object." *Exactly one destroyer:* `fetch_sub` is a read-modify-write on one modification order, so exactly one decrement observes 1. The page notes the fence could be an acquire load; the fence form is kept as the portable one. *Overflow:* Rust's `Arc` aborts when the count reaches `isize::MAX`; the y-- count is 64-bit and needs more handles than memory; a debug build asserts, a release build does nothing.

The `shared` test is one load of a header byte already in the cache line the count lives in; local-object paths are unchanged apart from that predictable branch. In native strict, types that are statically sync (`Mutex[T]`, `Channel[T]`, ...) skip the test and use the atomic path directly. This **replaces 5.4's "separate atomic pointer type"** with one handle type and a header flag, because `let const` instances flow through ordinary `@const` parameters of ordinary types and cannot be told apart statically.

**Rule B7, who runs the destructor.** A shared graph may not contain an instance of a class with `__destruct__` (`TransferError: 'File' has a destructor, so it cannot be shared between tasks; copy it, or keep it in one task`). Reason: the last handle may be dropped on any worker, and a user destructor running on an arbitrary thread's schedule would make output depend on timing. `__copy__`-only types are allowed (the hook runs once, in the freezer, at freeze-copy). The contents of a `Mutex[T]` are different: they are local-mode objects owned by the mutex and touched only while the lock is held (lock and unlock are the acquire and release that make the non-atomic counts safe); if `T` has a destructor, it runs inside whichever task drops the last handle of the mutex, in that task's context.

**Rule B8, no hidden mutation in frozen nodes.** Frozen and shared nodes must not be written by reads. Audit list for stage 1: lazy caches of `FunctionObject` (`isCtor`, `plainCall`, `cache`, `singleArgCache`, `objects.hpp:1369-1370`), string hash caches, dictionary iteration counters, generation counters (those are bumped only by mutators, which a frozen node refuses). A function value in a frozen graph is allowed only if its caches are initialised at freeze time, otherwise it is a `TransferError`. Closures with `@` captures are refused as before (10.1).

**Rule B9, cycles.** Freezing or sharing a graph that contains a cycle is a `TransferError` in v1 (`cannot share a value that contains itself: a.next.next is a`). Reason: native has no cycle collector, so a cyclic shared graph would leak, and the VM collector (below) must not scan shared nodes. Plain local cycles are unchanged, and a cyclic graph can still be sent as a *move or copy* (it arrives local). Relax later with a shared-graph collector if needed.

**Enforcement that a frozen node is never written.** The `const` flag is a path property (verified above), so a frozen node needs a heap-level guard: VM `HeapObject` gets a `frozen` bit set by the freeze, and every mutating path tests `isConst || frozen` (`XCtx::mut()` and the container write paths in `vm_ops.cpp`); native frozen nodes test `shared` in the mutating setters of containers and instances, which strict already routes through its const checks. After a freeze in place or a freeze-copy no non-const handle to a frozen node exists in any task, so this guard is belt and braces; it matters because the flag is the only thing today's `ConstError` rests on, and a runtime bug must become an error, not a race.

**VM specifics (supersedes the "one predictable branch" in 10.1).** The VM's counts are `std::shared_ptr` counts. libstdc++ switches those to atomic operations once the process is multi-threaded (stated from memory, not fetched: verify with `nm`/benchmark in stage 1), so there is no per-object `shared` bit to branch on and the cost of multi-worker is paid on every `Value` copy, not only on shared objects. Therefore: (1) with `--workers=1` (the default for the VM until the gate passes, and always for `--deterministic`) no thread is created, `shared_ptr` stays non-atomic and nothing changes; (2) a multi-worker VM is opt-in and its gate is "at most 10% on the existing benchmark set with 4 workers and one task", measured, not the 1% of native, because 5.7 already says the VM competes on memory and switch cost; (3) if the gate fails, multi-worker stays a native feature and the VM keeps tasks on one worker (and the blocking pool for `Thread`). A custom intrusive count for `HeapObject` would give the shared bit but touches every `Value`; rejected. The cycle collector's global list (`gc_head`) moves into `TaskCtx` in stage 1: each task has its own list and its own collection, run by whichever worker runs the task at a safe point; frozen nodes are unlinked from the list at freeze and are freed by count only (B9 keeps them acyclic); an object moved across a task boundary is relinked in the receiver's list by the transfer walk. This is the answer to "a task migrates between workers": the list belongs to the task, not the worker.

Cost: native, local paths gain one predictable branch (gate 1% as in 10.1, unchanged); shared paths pay one atomic per handle copy. VM: as above. Freeze-copy costs one deep copy per crossing of a non-fresh `let const` (the strict lint of 10.3 already notes copies into loops; add `note: 'table' is copied when it is made const because 'raw' still holds it; build it directly as 'let const table = ...'`).

Tests: (a) TSan-clean conformance with 1..16 workers, with the freeze examples below; (b) a stress where 8 tasks copy and drop handles of one frozen graph 10M times and a counter in a destructor-less `Atomic` shows each node freed exactly once (native: counting allocator; VM: `weakptr` expiry count); (c) a freezer thread publishing through a channel while receivers read at once (TSan must see release/acquire); (d) `TransferError` texts for a destructor type, a cyclic graph, a function with uninitialised caches, a closure with `@`; (e) freeze in place versus freeze-copy: after `let const t2 = alias`, writing `alias` works and `t2` is unchanged; after `let const t = build()` there is no other handle (a debug check asserts count 1); (f) loom-style or fuzzed-schedule test of the runtime's own `dec` (two threads, last-release race, instrumented destroy counter); (g) a write to a frozen node through a hand-built alias in a VM unit test raises `ConstError` (the guard works even when the flag is lost).

### 12.3 C. Cancellation cleanup that can block

**Rule.** Cleanup code runs *shielded*, but the shield has a time limit, the *cleanup grace* (default 5.0 s, run flag `--cleanup-grace=SECONDS`, per-program constant `Task.cleanup_grace`). Cleanup code is a `finally` block, a destructor, or a `catch CancelledError` body, while unwinding because of cancellation. Inside it:
1. Blocking operations (send, recv, lock, join, sleep, I/O) and loops are allowed and are not cancelled by the pending cancellation.
2. The grace is a budget of *time spent in shielded cleanup by this task*, summed over all its cleanup blocks, starting at the first shielded entry. It is a monotonic-clock budget (virtual clock under `--deterministic`).
3. When the budget is used up, the shield ends for that task: the next suspension point or back-edge check inside cleanup raises `CancelledError` (sticky, as before), with the text `cleanup did not finish within 5.0 s: task 'worker' (line 3) is blocked in Channel.send (line 4)`. That error unwinds out of the current cleanup block.
4. Outer cleanup blocks of the same task still run, but unshielded: they run until their first blocking call or back-edge, then are cut off the same way. Non-blocking cleanup always completes.
5. If cleanup raises any error while the task is unwinding for cancellation, the task still ends as *cancelled* (the stop is what was asked for and is sticky); the cleanup error is not lost: it is attached as an entry of the task's error list (`e.cleanup_errors`) and is reported by the joiner as a separate entry of the aggregate error. A cleanup error while unwinding for another error E follows the existing rule of `finally` (the new error replaces E, E becomes its `cause`); nothing new.
6. Scope exit that joins children waits for them, always (a task cannot be abandoned: structured concurrency). Children are cancelled at once and in parallel, and each has its own grace, so the wait is bounded by about (depth of the task tree + 1) x grace *except* for tasks inside an FFI call or a blocking-pool job, which have no suspension point (10.7): for those the runtime prints `warning: task 'x' is still inside an FFI call 5.0 s after it was cancelled (line N)` once per grace period and keeps waiting. There is no forced kill (owner).

```
define function worker(out: Channel[str]): {
   try: { run_job() }
   finally: { out.send("finished") }   ~ blocks if 'out' is full and nobody reads
}
let out = Channel[str](1)
out.send("filler")                      ~ now full
let t = spawn worker(out)
t.cancel()
~ after 5.0 s the task ends:
~ CancelledError: cleanup did not finish within 5.0 s: task 'worker' (line 2) is blocked in Channel.send (line 4)
```

Lint (note level, strict): `note: out.send in a 'finally' block can block; if the task is cancelled it is cut off after the cleanup grace (use out.send(x, timeout: 0.5), or out.try_send(x))`. `send(timeout:)` and `try_send` follow `recv(timeout:)` of 10.7.

Why sound. Cancellation stays reliable (a bound exists), cleanup stays useful (it normally finishes far inside the bound), and there is no new rule to learn: the shield is the existing "cancellation is off in cleanup", now with a clock, and the cut-off reuses the sticky `CancelledError`. The invariant: *a task that has been asked to stop reaches its end after at most grace + the time of its non-blocking work, unless it is inside FFI.* This is the Trio design with a default instead of a manual timeout: Trio lets cleanup block by shielding ("create a new scope and set its shield attribute to True"; `move_on_after(CLEANUP_TIMEOUT, shield=True)` for a cleanup timeout; https://trio.readthedocs.io/en/stable/reference-core.html, fetched, sections on cancellation semantics and `CancelScope.shield`) and notes that shielding "only applies to outside cancellations", so the cleanup deadline still fires. Kotlin makes the programmer write `withContext(NonCancellable) { ... }` in `finally` and does not bound it (https://kotlinlang.org/api/kotlinx.coroutines/kotlinx-coroutines-core/kotlinx.coroutines/-non-cancellable/, fetched; the cancellation guide page returned empty twice and is not cited): an unbounded cleanup is possible there, which is the reviewer's complaint. y-- gives the programmer the safe default and no syntax. Java's `StructuredTaskScope` (JEP 453) could not be fetched (HTTP 403), so no claim about it is made; Go has no cancellation of a goroutine at all, only cooperative `context`, which is why a blocking `defer` there is simply a leak.

Cost: nothing on the normal path; on cancellation a timer per cancelled task that entered cleanup (one timer-wheel entry). VM: the grace deadline is a field of `TaskCtx`; the cancellation check at suspension points and back-edges tests `cancelled && !(in_cleanup && now < deadline)`. Native: same, in the runtime's check function. Tests: the example above (cut off at the grace, with grace set to 0.2 s in the test); cleanup that finishes in time (works, no error); cleanup that raises while cancelled (task ends cancelled, `cleanup_errors` has it, joiner's aggregate lists both); nested `finally` blocks sharing one budget; a child in cleanup blocked for ever while the parent scope exits (parent waits up to the child's grace only); FFI-blocked child (warning every grace, still waiting); under `--deterministic` the same test passes with no real sleeping.

### 12.4 D. Priority inheritance, exactly

**Definitions.** Each task has a *base* priority (`low`, `normal`, `high`; a child starts with its parent's *base*, not its boosted level, so a boost never leaks into children) and an *effective* priority. Waits that carry inheritance: `Mutex`, `RwLock` (write and read holders), `join` (the joined task, including the implicit join at scope exit). Channels, `select`, sleep and I/O carry none.

**Rule.** The effective priority of a task is the maximum of its base and the effective priority of every task that is currently waiting on something it holds (a lock, or its own completion for a joiner). It is a pure function of the current wait graph, recomputed at every wait-graph change and never lazily.

Because there are three levels, no tree is needed (the Linux rt-mutex keeps a priority-sorted tree per lock and per task; https://docs.kernel.org/locking/rt-mutex-design.html, fetched: "top waiter" is "the highest priority process waiting on a specific mutex", and "the top of the task's PI tree is always the highest priority task that is waiting on a mutex that is owned by the task"). Each task keeps `waiters_at[3]`, the number of waiters at each level across all locks it holds and all joiners; its boost is the highest level with a non-zero count. This handles every case the reviewer lists:
- *Several high waiters on one lock:* counted, not maxed. Two high waiters make the count 2; the holder drops back only when both have gone.
- *A task holding several locks:* the counts add up over all held locks; it drops back only when no waiter of the boosting level remains on any of them.
- *Transitive:* A (high) blocks on lock X held by B (low); B is itself blocked on lock Y held by C (normal). Walk: A joins X's waiters; B's `waiters_at[high]` becomes 1, so B's effective level rises to high; B is waiting, so its entry in Y's waiter list moves from low to high; C's `waiters_at[high]` becomes 1, so C's effective level rises to high; C is not waiting on a managed wait, so the walk stops. The same loop is the rt-mutex "PI chain" walk ("all the tasks up the chain ... must have their priorities increased"). It stops at the first task whose effective level does not change, at a task that is running, runnable or blocked on something without a holder, or at the depth cap (1024; a longer chain stops boosting and logs once, like the maximum lock depth of the kernel's walk).
- *The same walk detects deadlock:* if it reaches the waiter itself, that is the cycle of 10.4 case 1, raised as `DeadlockError` instead of boosting. One walk, two purposes. (Priority inheritance by itself does not prevent deadlock; the slides of the TU Dresden RTS course and the secondary sources found by search agree, the paper's text was not fetched.)
- *When priority is lowered:* at every event that removes a waiter: unlock (the waiter that gets the lock moves from the old holder's counts to the new holder's), a waiter's timeout, a waiter being cancelled, a joined task ending, a lock destroyed. The holder's count at the waiter's level is decremented; if its effective level drops and it is itself waiting, the same walk runs with the lower level (the entry in the next lock moves down). A holder that releases the last contended lock loses the boost in the same operation. A task that is running keeps running; effective priority only decides which queue it enters when it is next queued, and a task already queued at the old level is queued again at the new one with the stale-entry flag of 10.6.
- *Read holders of a `RwLock`:* a waiting writer at level p adds one to the count at p of every current reader; a reader that arrives while a writer waits queues behind the writer (writer preference) and is itself a waiter; a reader that leaves removes itself from the writer's boost bookkeeping.

```
let a = Mutex(0)
let b = Mutex(0)
~ low task L holds 'b'
~ normal task N holds 'a' and waits for 'b' (so N waits on L)
~ high task H waits for 'a'
~ chain: H -> N -> L. Effective levels: N = high, L = high.
~ When L unlocks 'b': L drops to low, N runs (high), unlocks 'a': N drops to normal, H runs.
```

Synchronisation of the bookkeeping: the walk takes the task's inheritance lock and the lock's waiter lock hand over hand, at most two at a time (the documented discipline of the kernel's chain walk: "at most two locks at a time"), and retries from the start if the chain changed under it. In `--deterministic` mode (one worker) there is no concurrency to guard.

Cost: uncontended lock paths touch nothing. A contended block costs one walk of the chain length, with three small counters per task. Implementation: VM and native share the runtime. Reference for the protocol: Sha, Rajkumar, Lehoczky, "Priority Inheritance Protocols: An Approach to Real-Time Synchronization", IEEE Trans. Computers 39(9), 1990 (https://www.math.unipd.it/~tullio/RTS/2009/SRL-1990.pdf found by search, not fetched or read: only the confirmation from secondary summaries that basic priority inheritance is transitive, that transitive inheritance arises only with nested critical sections, and that the priority ceiling protocol, which y-- does not use, forbids transitive blocking).

Tests (single worker, deterministic): the chain above, checking the order of execution and each task's effective level through a debug hook (`Task.effective_priority()` exists only under `--debug-sched`); two high waiters on one lock (holder stays high after the first releases interest by timeout, drops after the second); a holder of two locks with a high waiter on each (drops only after both); a waiter that is cancelled lowers the holder; a joined child boosted by a high joiner, and boosted through the parent's own wait on it (parent waits on child at scope exit); a lock cycle raises `DeadlockError` and does not boost; a 2000-task chain stops at the cap without a crash; low still runs under a stream of high (aging tick of 10.6 is untouched).

### 12.5 E. `Task.each`, `map`, `fold`: what the loan covers

**Rule.** The helper tasks never see mutable data. For `Task.each(items, f)`, `map` and `fold`, the runtime applies the *sharing rule of 12.2* to `items`, to the capture list of the lambda and to the initial value of `fold`:
1. If `items` is already frozen (`let const`), it is used as it is: nothing is copied.
2. If `items` is a list or tuple whose elements are all scalars (int, float, bool, fixed-width ints, `str`, `bytes`, `None`), it is loaned zero-copy as a scoped borrow. This is sound because the caller is blocked inside the call, no other task can reach the list (R2), the helpers only get const views, and scalar elements have no counted children to race on. The check is the declared element type in strict (`list[int]`) and a tag scan in the VM, done once per call (O(n), the same order as the loop itself).
3. Otherwise `items` is **freeze-copied** (12.2, rule B2.2): a deep copy that is frozen and shared. The helpers read the copy; the caller's list is untouched and stays mutable after the call returns.
4. Anything the freeze refuses is a `TransferError` at the call, with the path to the offending node.

So the loan covers the collection storage, every element, everything reachable from an element, and the closures inside elements: all of it is in the frozen copy, never in the caller's mutable graph. Elements holding `@` references, closures that capture by reference (`@n`) or capture mutable values by value, instances with `__destruct__`, cyclic graphs, and thread-affine FFI objects are refused; a closure that captures only frozen values, sync objects or scalars is allowed and callable from helpers. The lambda receives each element as `@const x`: a const view of a frozen node, so a write is a `ConstError` by the flag *and* by the heap guard.

```
let const weights = [3, 1, 4]                         ~ frozen: shared, no copy
let counts = [0, 0, 0]                                ~ scalars only: loaned, no copy
let total = Task.fold(weights, 0, define lambda function<<>>(acc: int, x: int) -> int: { return acc + x },
                                  define lambda function<<>>(a: int, b: int) -> int: { return a + b })

let obj1 = Item(1)
let obj2 = Item(2)
let items = [obj1, obj2]                              ~ elements are instances: freeze-copied for the call
Task.each(items, define lambda function<<>>(x: Item): { x.count = x.count + 1 })
~ ConstError: cannot change 'x.count': 'x' is a read-only element of Task.each (line 12)
~ strict: compile error with the same text (const-write)

let n = 0
let fs = [define lambda function<<@n>>(): { n = n + 1 }]
Task.each(fs, define lambda function<<>>(f: function): { f() })
~ TransferError: element 0 of 'fs' is a closure that captures 'n' by reference (@n); Task.each cannot share it
```

Why sound. The invariant is the one of R2 and 12.2: two tasks may reach one object only if it is frozen or sync. The loan is not a special case of `@const`; it is the ordinary freeze, so the earlier "valid because the caller cannot run meanwhile" argument (10.8), which depended on the const *flag* holding for every alias, is replaced by an argument that does not depend on the flag. The zero-copy case for scalar lists is the only borrow, and it is sound for a reason that does not involve aliases: scalars carry no references, and the owner is blocked.

Cost: frozen or scalar `items`: none. Other `items`: one deep copy before the helpers start, at most the cost of reading the data once; the parallel work is usually at least that much. Strict gives `note: 'items' is deeply copied for Task.each; make it 'let const' to share it`. Results of `map` and `fold` come back as ordinary results: moved to the caller in order (the "task result" crossing, 12.6). `each_mut` stays out of v1 (10.8).

Implementation: VM and native call the transfer function in "share" mode (the same walk as spawn); the scalar case is a type test before it. Tests: `let const` list (no copy: counter `--trace-transfer` says 0 nodes copied); scalar list (0 copied); list of instances (n copied, caller's list unchanged afterwards and still writable); element write attempts through `x.count = ...`, through a method that changes `self`, and through a closure stored in an element (all errors); closure with `@n` in an element (TransferError text pinned); `__destruct__` element (TransferError); cyclic element (TransferError); the sum of 10M equals the serial sum on 1..16 workers; `--deterministic` gives the same result; an element that aliases another element (`[t, t]`) stays aliased inside the copy (memo).

### 12.6 Task completion: what happens, in order

The completion sequence is one function in the runtime (`finish_task`), run on the task's own stack by the worker that runs the task, except the last two steps. It is the same in VM and native.

**Normal end (the body returns a value).**
1. The return expression is evaluated, in the task.
2. Every scope of the body exits as it does in any function: locals are destroyed in reverse order of declaration, innermost scope first; task handles declared in a scope are joined at that point (children are therefore finished before their parent's locals die; children of a body that exits normally are joined without cancelling, 10.7); destructors (`__destruct__`) run here, in the task; lock guards are released; `finally` blocks run.
3. The captured values (the task's own copies and its shared handles) are released, in reverse order of the capture list. Shared handles are released with the atomic decrement of 12.2.
4. The result is *transferred* (the walk of 10.3 in move/copy mode): everything the task owned is now unshared, so nodes held only by the result move for free; frozen and sync parts are shared; a reference or a closure with `@` captures makes step 4 fail with `TransferError`, and the task then ends as in "by error" below. The transfer runs after the destructors on purpose, so the result reflects any change a destructor made, as for an ordinary function call; hooked types are never moved (10.3).
5. The result is stored in the task record and the state word is set to `DONE` with a *release* store (cancellation and error states likewise). `cancel()` after `DONE` is a no-op.
6. Joiners are woken (they were queued on the record's waiter list; each woken joiner reads the state with *acquire*, so it sees the result). The wake of a joiner is a "run next" hand-off on the same worker when possible (5.1).
7. The worker switches away for the last time and *then* frees the stack: native, the scheduler (on its own stack) returns the stack to the worker's magazine, because a stack cannot be freed while running on it (the context-switch prototype's `release`, 10.2); VM, `StackLife::kill(0)` marks every slot dead and the stack slot goes back to the slab. By R1 nothing outside the task points into the stack, and the result no longer aliases it (step 4), so the release needs no further synchronisation.
8. The task record lives while any handle exists (a `Task` is a shared object, 12.2) and holds the result until the last handle goes; a detached task's result is dropped at step 5.

`join()` can be called by several tasks and several times: each call returns a transfer copy of the stored result (a move for the last handle is an unobservable optimisation, 10.3); the implicit join at scope exit discards the result without copying. `join()` of a failed task re-raises that task's own error, not wrapped.

**End by error.** An uncaught error E reaches the top of the body. Unwinding runs the same step 2 with cancellation of the children first (10.7: a scope that exits by error cancels the tasks still running in it, then joins them), `finally` blocks and destructors run (an error they raise replaces E and E becomes its `cause`, as today), step 3 runs, and E is the task's outcome. E is transferred like a result (message, type, code, line, column, traceback and user fields); if its fields cannot cross (they hold a reference or a hooked object) the joiner gets `TaskFailedError` (new class, child of `Error`): `task 'x' failed with ValueError: message` plus the traceback text, and the original class is lost (documented). State `FAILED` (release), joiners woken, stack released as in steps 5-8.

**End by cancellation.** `CancelledError` reaches the top of the body. Unwinding is the shielded cleanup of 12.3 with the grace budget, children are cancelled at once and joined (not cut off by the parent's budget, 12.3 rule 6), cleanup errors are collected into the outcome. State `CANCELLED` (release). Steps 3-8 as above; the result slot holds no value.

**Aggregate errors at a scope exit.** The scope first waits for all its tasks (cancelling them first if it is itself unwinding by an error or a `return`/`break` past them). It then builds one `AggregateError` (new class, child of `Error`; `e.errors` is the list), entries in the order the tasks were *spawned* (not the order they finished, so the output is deterministic), containing:
- the error unwinding the scope, if any, as the first entry;
- the error of every task that failed;
- the `CancelledError` of a task that was cancelled by someone else (`t.cancel()` from another task, `cancel_after`, a fail-fast group), when the joining scope's own task is not cancelled (10.10 (c)); the cancellations the scope itself caused by unwinding are *not* entries, because that is the scope's own doing and would bury the real error;
- the `cleanup_errors` of every cancelled task.
With no entries, nothing is raised. `join()` of one task never aggregates. This clarifies 10.10 (c).

Tests (stage 0, `.ymm` + `.expected`): the order of destructor output for a task with locals, captures and a child (locals, then captures, then result); a destructor that changes an object the result holds (the result shows the change); a result with an `@` closure (task fails with `TransferError`, joiner sees it); two failed tasks plus a cancelled one: aggregate order equals spawn order on 20 seeds; scope unwinding by error with two siblings still running (siblings cancelled, aggregate is `[E]` plus real errors only); `join()` twice and from two tasks; an error whose field holds an `@` closure (`TaskFailedError`); a detached task that fails (see open choice 7 below); stack release under ASan (no use after free) and a 10M-task leak run (RSS flat).

### 12.7 Updates to the stage-0 conformance list (10.9)

Add to the suite that must exist, and fail, before any runtime does:
1. 12.1: the load-then-store program finds `1` within 100 seeds; replays; seed ranges; virtual clock; `switch=P`.
2. 12.2: freeze in place / freeze-copy / write-guard tests (a, e, g), the four B7-B9 `TransferError` texts, the VM `gc_head` per-task test (a task migrates between workers during a collection: no object of another task is scanned or freed).
3. 12.3: all cleanup tests above, with grace 0.2 s.
4. 12.4: the chain, multi-waiter, multi-lock, cancel, join and cap tests.
5. 12.5: the `Task.each` table above.
6. 12.6: the completion-order tests above.
7. Moved from stage 4 to stage 1/2: the `TaskCtx` split now includes `gc_head`, `gc_alloc_count`, a `StackLife` per task, the grace deadline, the cancel flag and the inheritance counters; stage 2 (single worker) includes the deterministic sync-point switching, priority inheritance and the completion sequence, all of which are single-thread logic; stage 4 keeps the shared bit, atomic counts, TSan and the loom-style tests of `dec`.
8. TSan (stage 4) gate extended: the 12.2 tests (b), (c), (f) on 1..16 workers.

### 12.8 What this section supersedes

- 5.5: "every interleaving bug can be replayed" is replaced by the claim of 12.1.
- 5.4 last sentence ("a separate atomic pointer type"): one handle type with a `shared` header flag; statically sync types may skip the test (12.2).
- 10.1, "Atomic counts": the VM "one predictable branch on the rc path" is wrong (VM counts are `shared_ptr`); see the VM paragraph of 12.2. The 1% gate stays for native only; the VM gets the 10% gate and the single-worker default. 10.1's "VM references ... to be checked": answered above, (stack id, index) pairs with a generation, fixed stack kept.
- 10.1/5.4, what may be shared: frozen graphs are hook-free (B7), acyclic (B9) and have no hidden mutation (B8).
- 10.6: the `join` and lock inheritance sentence is replaced by 12.4 (counts per level, transitive walk, lowering rules, children inherit the base level).
- 10.7, "cancellation is off in cleanup": replaced by the time-limited shield of 12.3. The statement "`finally` that does a blocking `send` while cancelled (works)" remains true until the grace expires; its test now runs with the grace.
- 10.8, "the element is given to the lambda as `@const` (a read-only loan, valid because the caller cannot run meanwhile)": replaced by the freeze rule of 12.5 (zero-copy only for frozen and scalar lists).
- 10.10 (c): entries rule clarified (12.6).
- 10.11 "Unverified" local facts: references (representation), const depth, error root: now verified, see the list at the top of section 12. The remaining unverified items of 10.11 (external citations) are updated in 12.9.

### 12.9 Sources, fetched versus not

Fetched and read this round: Rust nomicon `Arc` clone and drop pages (quoted above); Linux rt-mutex design (https://docs.kernel.org/locking/rt-mutex-design.html: top waiter, PI tree, chain walk, lowering on release, deadlock flag in the walk, two-lock discipline, depth limit exists but no number); Trio reference core (shield, blocking cleanup, `move_on_after(..., shield=True)`; only the first 100,000 of 214,992 characters were read); Kotlin `NonCancellable` API page; rr home page; loom README; Go race detector article; Clang ThreadSanitizer page. Search results only (abstracts, not read in full): CHESS OSDI 2008 and the Sha-Rajkumar-Lehoczky 1990 paper (secondary summaries on transitivity). Could not fetch: Kotlin "cancellation and timeouts" guide (empty result twice); JEP 453 (HTTP 403); the text of the 1990 paper itself. From memory and unchecked: libstdc++ `shared_ptr` becoming atomic once the process is multi-threaded; that Trio's current default for exception groups is "strict"; order-recording replay literature (Instant Replay, LeBlanc and Mellor-Crummey, 1987); PCT (probabilistic concurrency testing, Burckhardt et al., ASPLOS 2010) as the model for the randomised priority variant of the seed search. All numbers (5.0 s grace, 1/4 switch probability, depth cap 1024, 10% VM gate) are proposals, not measurements.

### 12.10 Open owner choices

1. **Cleanup grace**: time-limited shield, default 5.0 s, `--cleanup-grace`. Recommendation: yes, 5.0 s. Alternative: unbounded shield (Kotlin, simplest, keeps the reviewer's hang) or no shield (Trio default, cleanup cannot block at all).
2. **`AggregateError` shape**: always an `AggregateError` at scope exit, even with one entry; `join()` of one task is unwrapped. Recommendation: always aggregate (stable shape; `catch AggregateError as e do: { e.errors }`). Alternative: unwrap a single entry (easier for existing `catch ValueError`, but the type changes with the number of failures).
3. **Shared objects with `__destruct__` and cyclic shared graphs are `TransferError`** in v1 (B7, B9). Recommendation: yes; relax later with a shared-graph collector and with "destructor runs in the dropping task" if wanted.
4. **VM multi-worker**: opt-in, 10% gate, default one worker until the gate passes; native keeps the 1% gate. Recommendation: yes. Alternative: intrusive counts in `HeapObject` (a large refactor) to get a shared bit in the VM.
5. **Deterministic mode switches at every sync operation** (default probability 1/4), plus a seed range `A..B`. Recommendation: yes; record/replay of real multi-worker runs and exhaustive preemption-bounded search later.
6. **`Task.each` over mutable non-scalar items is freeze-copied** (with a note), zero-copy only for frozen and scalar lists. Recommendation: yes. Alternative: reject such items with an error telling the programmer to write `let const items` (stricter, no hidden copy).
7. **A detached task that fails**: recommendation is a printed error with traceback on stderr (`error: detached task 'x' failed: ...`), exit code of the process unchanged. Alternative: an error at the process exit with a non-zero code.
8. **`TaskFailedError` fallback** when an error's fields cannot cross a task boundary (original class lost). Recommendation: yes; the alternative is to reject such error classes at `throw` time inside tasks, which is much more invasive.

Owner answers to 12.10 (2026-12-17): cleanup grace 5 s then sticky cancel (configurable budget); scope exit always raises `AggregateError`, explicit `join()` raises the task's own error; shared frozen graphs may not contain `__destruct__` types or cycles in v1 (TransferError, relax later); multi-worker VM is opt-in with a 10% gate (native keeps 1%); deterministic mode switches at each sync operation with probability 1/4 and takes a seed range; `Task.each` freeze-copies mutable non-scalar items; a failed detached task's handling is CONFIGURABLE (e.g. `--detached-errors=print|exit|ignore`, default `print` to stderr with the exit code unchanged - default to confirm); an error whose fields cannot cross becomes `TaskFailedError` (class name, message, line). Still design only.

Owner 2026-12-17 (later): detached-task failure default confirmed as `print` (stderr, exit code unchanged), `--detached-errors=print|exit|ignore`.

## 13. Review round 3 (2026-12-17): runtime-owned values, hidden mutation, large frames

An external review of sections 11-12 accepted the language model and named five runtime gaps. All five are real. This section answers them and adds what a check of the VM headers found beyond them. Later sections supersede earlier ones; nothing here is implemented.

Verified locally for this section (`include/ylang/objects.hpp`): `StringObject` (line 232) has no hash cache (fields `value`, `literal` only), so the review's string example does not race today; but the rule below still covers it, because a later cache would. Lazy state that *does* exist, beyond the `FunctionObject` fields 12.2 already listed:
- `Chunk::globalCache` (line 1766, the `OP_GET_VAR` resolution of each name constant) and `Chunk::attrCache` (line 1780, the per-site `OP_GET_PROPERTY` / `OP_SET_PROPERTY` / `OP_INVOKE` inline caches, valid while `epoch == g_classEpoch`). Chunks are code: every task that calls a function runs the same chunk, so two VM workers fill the same slots. This is the largest hidden-mutation site, larger than the function caches.
- `g_classEpoch` and `Env` shape counters (line 1134): process-wide counters bumped when classes or environments change.
- `ClassObject::copyState` / `destructState` (lines 630, 640): `-1` until the first binding or instance, then cached.
- `OverloadObject::signatureCache` (line 378): filled on call.
- `FunctionObject::cache` / `singleArgCache` (lines 1377-1378) are the memo tables of cached functions (`isCached`), not only a speed cache: their content is visible behaviour (a memoised function returns the stored value).

Native strict code has no such caches (the emitter resolves names and members at compile time), so all of 13.2 concerns the VM and the runtime library, not emitted C++.

### 13.1 Runtime-owned values: ownership domains (review point 1)

Every heap value belongs to exactly one **domain** at a time. A domain is a list of objects with one owner that may walk it:

| domain | owner, who may walk it | enters | leaves |
|---|---|---|---|
| task | the task (the worker running it, at its safe points) | allocation in the task; a received value relinked by the transfer walk | sent, returned, or frozen |
| channel buffer | the channel (under its lock) | `send` moves the walked graph here | `recv` relinks it into the receiver's task domain |
| task result | the task record (under its lock) | the completion sequence (12.6 step 2) moves the result here | the record dies (last handle and all joiners gone) |
| thread hand-off | the `Thread.start` record | `Thread.start` | the thread's own domain takes it at entry |
| frozen | nobody walks it; freed by count only | freeze | the last count drops |

Rules:
1. **A domain is walked only by its owner**, and only while no other domain can touch its objects. Task domains: at the task's safe points. Buffer and result domains: never by the task collector; they hold the roots of their graphs, so nothing in them is garbage while they live.
2. **A domain that dies with objects in it collects them itself**: a channel destroyed with values still buffered, or a task record whose result was never joined, runs the cycle collector over its own list (single-threaded: the last holder is the only thread left touching it), then frees. This is what stops a cyclic graph parked in a buffer from leaking.
3. **Transfer is a domain move, not a scan**: the transfer walk (10.0 R2) already visits every node; it unlinks each node from the source list and links it into the destination list in the same pass. A node is in exactly one list before, during (the walk holds both locks in a fixed order: source domain then destination) and after.
4. **The collector refuses foreign nodes**: in debug and `--deterministic` builds each node records its domain id; a task collection that meets a node of another domain aborts with an internal error (a test hook, 13.6 test 1).

Native strict uses the same table: `ys::CReg` registrations move between per-task lists the same way, and a channel or record holding a cyclic class keeps its own registration list.

### 13.2 No hidden mutation through frozen or shared code (review points 1 and 3)

**Rule B8, restated for implementation level:** every object reachable from a frozen graph, a zero-copy loan (12.5), or code that several workers run, must be safe for concurrent reads at the implementation level. A lazy field that a read may write is either (a) filled at freeze time and never written after, (b) per worker, or (c) disabled for shared objects. Language-level immutability is not enough.

Applied:
1. **Frozen functions use no mutable call cache (review option 1, v1).** A frozen function's `isCtor` / `plainCall` are computed at freeze (they depend only on the function, not on arguments), and its call caches are bypassed. A **memoised** function (`isCached`) may be shared (owner 2026-12-17): its table is behaviour, so it is a **locked shared table** — one mutex per memoised function, held for the lookup and for the insert, not across the call itself (two tasks may compute the same key at once; the first insert wins and both return the stored value, so callers always agree). Which task fills an entry first depends on scheduling (reproducible under `--deterministic`). Stored keys and values are frozen at insert (they become shared objects); a key or value that cannot be frozen (B7/B9) raises `TransferError` at the call.
2. **Chunk inline caches (`globalCache`, `attrCache`) become per worker** in the multi-worker VM: an array of cache vectors indexed by worker id (12 workers x the current size; slots are small). Single-worker VM (the default, 12.2) keeps one copy, unchanged. Alternative rejected for v1: atomically published immutable slots (correct but slower on the miss path and harder to test). Option (c), disabling them under multi-worker, would cost the VM most of its property-access speed.
3. **`g_classEpoch` and `Env` shape counters**: classes and module environments are frozen before the first `spawn` in a multi-worker VM (definitions run at start-up; a class defined inside a task is local to that task and may not be sent). The counters then never change while workers run, so their reads need no barrier. A program that defines or changes a class after workers started gets the change only in its own task (it is a new class value, never shared).
4. **`ClassObject::copyState` / `destructState`**: computed at freeze (rule (a)); they depend only on the class.
5. **`OverloadObject::signatureCache`**: per worker like the chunk caches, or filled at freeze for frozen overload sets.
6. **Strings and bytes** (review point 3): `StringObject` has no lazy field today, so 12.5's zero-copy path for `list[str]` stands. B8 now forbids adding a lazy field to `StringObject` (or any scalar heap type) without making it freeze-time or per-worker; a `static_assert`-style audit test lists the fields of every type the scalar path accepts (13.6 test 3), so a new field fails a test instead of racing.

### 13.3 Concurrent copies of a stored result (review point 5)

The task record holds its result in the **task result** domain (13.1). Several joiners may ask for it:
1. **Frozen result** (immutable, hook-free): every joiner gets a new handle to the same frozen graph (count increment only). No copy, no hook.
2. **Otherwise**, each `join()` is a transfer copy **under the record's lock**: joiners are served one at a time, each copy runs in the joiner's task (its `__copy__` hooks, its domain, its errors). Hooks of one stored result therefore never run concurrently, and their order follows the order joiners took the lock (deterministic under `--deterministic`).
3. **A hook that raises** during a join's copy raises in that joiner only; the stored result is untouched and the next joiner copies again.
4. **The first and only joiner may move instead of copy** when the record knows no other handle exists (the 10.3 unobservable move, same rule).
5. Channel buffers need no such rule: each value is received once (a `recv` takes it out of the buffer domain).

### 13.4 Large stack frames (review point 4)

The software limit (11, trap 3) checks recursion at the prologue or back-edge: it cannot see a single frame larger than the headroom. Plan:
1. **Every stack slot gets a guard page.** The slab sets one `PROT_NONE` page at the bottom of each slot when the slot is first carved (one `mprotect` per slot for the life of the process, amortised like the slab itself), not per task. This replaces 10.1's "guard page only on large or main-thread stacks". Measure the cost in the prototype first (13.6 test 4); if it fails the 1M-tasks/s gate, fall back to item 3 only.
2. **Native code is compiled with `-fstack-clash-protection`** (GCC/Clang; MSVC probes pages by default through `__chkstk`): any frame larger than a page touches its pages in order, so a huge frame hits the guard page instead of jumping over it into another slot.
3. **The emitter checks large frames before the prologue**: a function whose locals the emitter knows are large (fixed arrays, big tuples) or that calls `alloca`-like runtime helpers gets an explicit `stack_left() < frame_estimate + headroom` test first, raising `RecursionError` the normal way (error return, trap 5). The C++ compiler can still inline and grow frames, which is why items 1-2 are the backstop.
4. **Hitting the guard page** is a crash with a clear message (`fatal: task 'x' overflowed its stack (frame too large for the task stack; raise --task-stack)`), not a `RecursionError`: catching SIGSEGV on the faulting stack and resuming is not attempted in v1. The VM is unaffected: its frames live in the VM stack array, not the C stack, and the C-stack part of a VM call is bounded.
5. The 4 KB headroom stays an observation of the prototype, not a bound: the stage-1 test runs glibc PLT resolution, `printf` of a long float, and an FFI call at exactly the limit on each platform before choosing the real headroom.

### 13.5 Multi-worker scaling (review remark on the 1 / 4 / 12 numbers)

Agreed: the prototype shows the switch is fast, not that the scheduler scales. 12 workers slower than 1 is the shared pool lock and global queue of the rig. Nothing in this doc may claim all-core throughput until stage 4 measures a tuned scheduler: per-worker run queues with work stealing (Chase-Lev deque), per-worker stack-slot pools with remote free, and a global queue only for injection from outside workers. Gate for stage 4: all-core short-task throughput at least 4x one worker on 6 cores. C++20 coroutine numbers are kept in table 11 for scale only: a resume/suspend is not a switch between independently scheduled stacks.

### 13.6 Stage-0/1 conformance tests added by this section

1. Domains: a channel destroyed with a cyclic graph buffered frees it (ASan leak check on); a never-joined result with a cycle is freed when the record dies; debug domain ids catch a collector touching a foreign node.
2. Hidden mutation: two workers call one frozen function with an int and a str argument 10^6 times each under TSan, no report; 8 tasks calling one shared memoised function on overlapping keys all get the same stored value per key, no TSan report; property access in a hot loop on 4 workers (chunk caches per worker) under TSan.
3. Field audit: a test lists the members of `StringObject`, `BytesObject` and every scalar type the zero-copy path accepts; adding a member fails it until B8 is re-checked.
4. Stacks: a task with a 64 KB local array on a 64 KB slot crashes with the guard-page message (not silent corruption of the next slot); slab carve cost with guard pages vs without, in the prototype, against the 1M tasks/s gate.
5. Results: 8 joiners on one non-frozen result with a `__copy__` hook that counts concurrent entries: the count never exceeds 1; a hook that raises in one joiner leaves the others' copies intact.

### 13.7 Open owner choices

1. **Chunk inline caches under the multi-worker VM**: per worker (recommended; memory grows by the cache size per worker, speed unchanged) or atomic immutable slots (one copy, slower misses).
2. **Memoised functions across tasks**: `TransferError` in v1 (recommended) or a locked shared table (results then depend on which task called first).
3. **Guard page on every task stack**: yes, if the prototype shows it keeps 1M tasks/s per core (recommended); otherwise software check + compiler probes only.
4. **Classes defined after workers start**: local to the defining task and never sendable (recommended), or a global class registry with locking.

Owner answers to 13.7 (2026-12-17): chunk inline caches per worker; memoised functions shared through a locked table (one mutex per function, lookup and insert only, first insert wins, keys/values frozen at insert) — 13.2 item 1 updated; guard page on every task stack if the prototype keeps 1M tasks/s per core, else compiler probes + software check; classes defined after workers start stay local to their task and are never sendable. Still design only.
