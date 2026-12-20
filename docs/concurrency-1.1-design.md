# Concurrency 1.1: many workers (design)

Status 2026-12-20. DESIGN ONLY: nothing in `src/` or `include/` changes with this document. Owner GO for a 1.1 design; the owner questions are in section 8.
**Implementation status 2026-12-20 (branch `conc/api11`):** the API features of section 4 are built in the VM at one worker (`RwLock`, `cancel_after`, priorities with inheritance, `Task.each/map/fold`, `Thread.start` as a coroutine); the native runtime and any second worker are NOT started. Owner answers: end of section 8. User documentation: `docs/concurrency.md` "Concurrency 1.1 API".
Base: `docs/concurrency.md` (what 1.0 does today in the VM), `docs/concurrency-proposal.md` (sections 8 decisions, 9 phase-1 measurements, 10 native runtime, 11 phase 2),
`docs/concurrency-design.md` (R1-R3, B1-B9, 10.6 priorities, 12.4 inheritance, 12.5 `Task.each`), `report.md` D158-D165, `include/ylang/task_rt.hpp`, `src/task_rt.cpp`, `src/conc.cpp`.

Facts about the code that this design rests on (read, not assumed):

* The native runtime has exactly one scheduler object `Sched S` (`src/task_rt.cpp`: run queue `std::deque<Task*> runq`, `cur`, timer `std::map`, `epfd`/`tfd`, the stack `Pool`, the rng and virtual clock) and two hot globals `g_budget` and `g_stack_limit` (`task_rt.hpp`). The header says it: "a Task is self contained (its own stack slot, wait link, task-local storage, join state). Only Sched knows about workers."
* `Channel<T>`, `WaitList`, `JoinState` have no lock: they rely on one worker. `TaskLocal<T>` is a table of `void*` in the task (`Task::tls`), so it already migrates with the task.
* The VM runtime (`src/conc.cpp`) runs every task as a ucontext/fiber coroutine on one OS thread, with `g_hot` / `g_taskCtx` switched per task and one heap and one collector list for all tasks (proposal 11, item 1).
* VM reference counts are `std::shared_ptr`. libstdc++ takes the non-atomic path while `__libc_single_threaded` is 1, i.e. while the process has never started a thread. One extra thread, even idle, costs 15-42% on object-heavy benchmarks (proposal 9.3: `field_read` +42%, `private_fields` +37%, `method_call` +36%, `list_sum` +26%).
* Native strict code (`include/ylang/strict_rt.hpp`) has three kinds of counts: instances `Obj::rc` (a plain `unsigned long long`, intrusive); shared cells (strings or lists inside lists, dict values, boxed variables; intrusive 64-bit count, "Single-threaded like `op`"); and `sp<T>` = `std::__shared_ptr<T, _S_single>` (a compile-time single-threaded policy, `YS_ATOMIC_RC` switches the whole program to atomic `std::shared_ptr`; a marker symbol makes a mismatch a link error). About 22 places still use plain `std::shared_ptr` (`LG = shared_ptr<LCore<V>>`, `AliveG`, `Fn` identity ids). Those become atomic the moment a second thread exists, exactly like the VM's.
* The native allocator is `ys::slab` (`strict_rt.hpp`): 8-byte size classes up to 256 bytes, free lists in `inline void *heads[]` (a plain global), 64 KiB blocks, no header, memory never returned. Per-thread state in `strict_rt.hpp`: `thread_local disp_depth`, `nest_depth`, `hk_stack()`, `active()`.
* Today's rule for what crosses a task boundary (design R1-R3, `docs/concurrency.md`): a plain value is copied (or moved when the compiler proves last use), `@const x` shares a frozen `let const` value, `@x` is allowed only for Mutex, Atomic, Channel, Task. FileStream is task-local. So two tasks can reach one object only if it is frozen or a sync object (rule B1, design 12.2).

## 1. Goals, and what changes for the user

Goal: the same programs run faster on several cores. Nothing in the language changes meaning.

* No new rule for existing programs. Every `tests/concurrency/` program keeps its expected output under `--deterministic` (which stays one worker, section 3). Programs that never wrote a race cannot have one: the transfer rules already forbid sharing mutable data.
* What the user sees: wall time of CPU-bound task programs divided by about the core count, a `--workers=N` flag (default: number of cores, or 1 for the VM until section 5 says otherwise), `Thread.start`, `RwLock`, `Task.each/map/fold`, priorities, `cancel_after`.
* What the user must still know: completion order of tasks is not defined (it already was not, `completion_order` test); two tasks that print interleave per `println` call, never inside a line (Q4 of the proposal: one atomic write per call under a per-stream lock; with workers this lock becomes a real lock, still one `write(2)` per call).
* Non-goal: a speed claim before the benchmarks of section 7.3 exist. Go and Tokio comparisons stay unproven (design 12 verdict, accepted).

## 2. Native multi-worker runtime

Scope: `include/ylang/task_rt.hpp` + `src/task_rt.cpp` (Linux x86-64), then the strict native emitter's use of it. The VM is section 5.

### 2.1 Structure

```
Runtime            one per process: worker array, global queue, depot of stack slots, steal/park state, shutdown flag
Worker (thread)    local deques (3 priorities), its own scheduler context (the `S.ctx` of today), local stack-slot magazine,
                   its own epoll + timerfd + timer heap, its own slab, thread-local g_budget / g_stack_limit
Task               unchanged shape (ctx, wq, tls, js, slot, state, cancelled) + `prio`, `eff_prio`, `home` (last worker), `state` becomes std::atomic
```

What of today's `Sched S` goes where:

| today (`Sched` member) | 1.1 |
|---|---|
| `runq` | per worker: three Chase-Lev deques (high, normal, low) of `Task*`, plus one global MPMC inject queue (mutex-protected `std::deque`; touched only by `spawn` from a non-worker thread, overflow, and every 61st tick) |
| `cur`, `ctx`, `iter`, `budget`, `g_budget`, `g_stack_limit` | `thread_local` in the worker (the header comment "only S, g_budget, g_stack_limit become per-worker" is exactly this) |
| `timers` (ordered map), `epfd`, `tfd`, `io_waiters` | per worker (2.4) |
| `live`, `live_head`, `root`, `root_done`, `draining`, `deadlock` | runtime-wide, `live` becomes `std::atomic<size_t>`, the all-tasks list is a lock-protected intrusive list (touched at spawn and exit only; or per-worker lists summed at drain) |
| `pool` (stack slots) | per-worker magazine of at most 64 slots, overflow and refill in batches of 32 through one global depot (mutex). A task freed on another worker returns its slot to the freeing worker's magazine (design 12.2 phrasing: no remote queue needed for records) |
| `det`, `rng`, `vclock` | force `workers = 1` (section 3); unchanged code path |

### 2.2 Scheduling and work stealing

* Spawn from a worker: push to the bottom of the worker's deque of the task's priority; the parent goes on running (1.0 rule: "spawn queues, the parent runs on"). Spawn from a foreign thread (`Thread.start` thread, main before `run`): inject queue.
* Next task: pop the bottom of the own deque (LIFO, cache-warm, good for fork-join); every 61st tick take from the global queue first; when empty, steal. Priority: high before normal before low per worker, except every 61st tick the lowest non-empty queue (design 10.6, no starvation).
* Steal: pick a random victim, `steal()` the top of its highest-priority non-empty deque (Chase-Lev, Le, Pop, Cohen, Zappa Nardelli 2013 memory orders: release on bottom publish, seq_cst fence in `take`, acquire/CAS on top). Steal one task at a time at first. Steal half is an optimisation for `Task.each` only (2.5).
* Deque storage: a growable ring per deque; a retired ring is freed at quiescence (the owner is the only grower; thieves may still read the old ring, so keep it on a per-worker retire list until the next grow or shutdown).
* "Run-next" slot: when a task wakes another (channel send waking the receiver) the woken task goes to the waker's run-next slot, not the deque. This gives ping-pong locality (today's 103 ns round trip must not regress). The slot is limited per round so it cannot starve the deque (design 5.1 "limited per round").
* Fairness: the back-edge budget (`task_tick`, `g_budget`) is per worker and only decides when a running task yields; with one task ready on a worker and no thieves it returns at once, as today ("the slow path ... returns at once when nothing else could run").

### 2.3 Parking and waking

Workers that find nothing park. The usual lost-wakeup trap is a push racing a park.

* Counters in one 64-bit word: `searching` (workers spinning in the steal loop) and `parked`. Rule (Tokio/Go): after a push, if `searching == 0` and `parked > 0`, wake one worker. A worker that finds work while `searching` and it was the last searcher wakes one more (chain wake). A worker that is about to park decrements `searching`, re-scans all deques and the inject queue once, and only then sleeps (the re-scan closes the race).
* Sleep primitive: `futex` on a per-worker word (or `eventfd` registered in the worker's epoll, which unifies "wake for a task" and "wake for I/O"). Recommendation: `eventfd` in the epoll set, since the worker already blocks in `epoll_wait` for timers and fds; one blocking point per worker, no second primitive. Cost of a wake: one `write(2)` (about 1-2 us); the searching counter keeps wakes rare.
* Spin: 50-100 steal attempts (about 5-20 us) before parking, so a ping-pong between two workers does not pay a syscall per message. Measured on the benchmark plan (7.3) before the numbers are fixed.
* Quiescence and deadlock (`DeadlockError`): today "no runnable task, no timer, no IO wait". With workers: all workers parked, global queue empty, no worker has a timer or I/O waiter, no live `Thread` / blocking-pool job / FFI object (design 10.4 case 2). The last worker to park runs the check under the runtime lock (a counter `active_workers` reaching zero), then cancels and unwinds the blocked tasks exactly as `loop()` does now. The join/lock-cycle detection (design 10.4 case 1) is unchanged: it follows holders, not workers.

### 2.4 Timers and I/O: per worker, with migration

Options: (a) one shared timer thread and epoll; (b) one epoll + timerfd per worker; (c) one dedicated I/O worker.

Recommendation (b). A task that sleeps or waits on an fd registers in the epoll set and timer map of the worker it runs on, and is woken by that worker's `epoll_wait`; when woken it is pushed to that worker's deque (any worker may steal it afterwards). This keeps today's code (`fire_timers`, `poll_io`, `idle_wait`) nearly unchanged, per worker, with no cross-thread timer structure. Cost: a sleeping task is tied to one worker's loop until its deadline; if that worker is busy running a long task between back-edges the timer fires late by at most one budget of loop turns (10,000 turns, microseconds). A worker with timers never parks longer than the next deadline. A cancel or wake from another worker removes the entry under a per-worker lock (the map is guarded by a small spin/mutex taken only by wake-from-outside and by the owner at insert/fire; the fast path of the owner without waiters takes nothing, using an `std::atomic<size_t> timer_count` check).
Rejected: (a) a single timer structure is a contention point at the scale the design targets (a million sleeping tasks); (c) wastes a core and adds a hop.
`wait_fd` of the same fd from two workers (a task migrated) is not a case: one task waits on one fd at a time and stays registered on the worker that parked it. A level-triggered fd read by a task that was stolen mid-wait does not exist because a waiting task is not in any deque.

### 2.5 Task migration, TaskLocal, the stack

A task moves between workers only at a switch point (it is parked, then pushed to a deque by whoever wakes it, then popped or stolen by another worker). The push/pop pair is a release/acquire hand-off, so everything the task wrote before parking is visible on the new worker: this is the whole memory-ordering argument for non-atomic counts of non-shared objects (2.6).

Hazards, each with its rule:

1. **TLS caching across a switch.** GCC treats the address of a `thread_local` as constant within a function and may cache it across `ys_ctx_switch`; a task resumed on another worker then uses the old worker's variable (the stage-0 prototype of design section 11 hit exactly this: lost tasks, hang). Rule: the runtime reads worker-local state only through `noinline` accessors (`worker()`), compiled with an `asm volatile("" ::: "memory")`; `g_budget` and `g_stack_limit` become fields of the `Worker` struct reached through `worker()`, not bare TLS, except where measured as hot (then a `__attribute__((noinline))` reload after every switch). `strict_rt.hpp` `thread_local`s (`disp_depth`, `nest_depth`, `hk_stack`, `active`) are the same problem: they must become `TaskLocal<T>` (a per-task table, already migration-safe) or live in a struct switched with the task, like the VM's `g_hot`. A TSan/grep gate: no `thread_local` in `include/ylang/*rt*.hpp` outside `worker()` (test 7.1).
2. **`TaskLocal<T>` on migration.** Already correct: `tls_slot(key)` indexes `Task::tls`, which belongs to the task. Cost per access is the lookup of the current task through `worker()`. Strict native programs that have no tasks pay nothing.
3. **C++ exception globals** (`__cxa_get_globals`): saved and restored per switch today. Per-thread; with migration the restore writes the new thread's globals. No change needed, but it is the reason the switch code must not be split from the swap of `eh()` (add a test: a task throws and catches across a yield while being stolen, 7.1).
4. **Stack slots and guard pages**: slots are process memory, any worker can run any slot. The SIGSEGV handler (`segv`, alternate stack `g_altstack`, a single 64 KB global) needs one alternate stack per worker thread (`sigaltstack` is per thread). `in_guard` walks `S.pool.chunks`; it becomes lock-free over an append-only chunk array.
5. **ASan fake stacks** (`Ctx::fake`): the annotations are per thread; a migrated task must call the "finish switch" on the new thread, which the existing code does on every switch.

### 2.6 Reference counts: which objects need atomic counts

Rule (design 12.2, B1; unchanged by 1.1): two tasks may reach one object only if it is a sync object or a node of a frozen graph. Every other object is reachable from one task, and a task runs on one worker at a time with a release/acquire hand-off at each migration. So:

* **Local objects keep plain (non-atomic) counts.** Instances (`Obj::rc`), shared cells, `sp<T>` with `_S_single`: no change in the hot path. This is where the single-worker speed is kept.
* **Shared objects need atomic counts**: (a) the sync types `Mutex`, `RwLock`, `Atomic`, `Channel`, `Task`/`JoinState` (the runtime owns these and can use `std::atomic` unconditionally; they are rarely copied, so the cost is irrelevant); (b) every node of a frozen graph.

For (b) there are two implementation options.

* **Option F1, a `shared` bit in the count word.** `Obj::rc` and the cell count are 64-bit: reserve the top bit. `inc`: `if (rc & SHARED) atomic_add else rc++`. Cost: one predictable branch on each count change of an instance or cell; code size grows slightly (inc/dec are inlined in generated code). `freeze` walks the graph once and sets the bit on each node (rule B4: each node counted individually). Plain counts of nodes never become shared by accident: the freeze happens only for `let const` values at the crossing (`@const` capture, send of a frozen value), by a deep walk that also performs the B7-B9 checks (no `__destruct__`, no cycle, no hidden mutation).
* **Option F2, a separate pointer type for shared data** (design 5.4 phrasing: "native uses a separate pointer type for shared objects"). A frozen value would be a `shared_t<T>` type with an atomic count and a read-only API; the compiler knows statically which values are frozen (`let const`) and would emit the other type. The hot path of ordinary code is untouched (zero branches). The price is two representations of each container/instance (or a conversion copy at freeze), and `let const` values that flow into functions taking an ordinary parameter need a policy (a const view borrowed from a frozen handle held by the caller is fine; a stored copy needs F1's bit or a copy).

Recommendation: F1, gated. It is the owner's decision of 2026-12-16 (shared bit with atomic counts, gate under 1% overhead, fallback scoped borrows). The benchmark plan (7.3) measures it before anything else is built; if the gate fails, take the fallback already in design 10.1: frozen and sync objects may be captured at `spawn` only (scoped borrow, valid because tasks are joined before the owner's scope ends) and not sent through channels, which removes atomics from the hot path and costs only reply-channel patterns.

**The std::shared_ptr trap in native code (new finding).** Native strict code was made fast by `_S_single`. But the 22 remaining plain `std::shared_ptr` uses in `strict_rt.hpp` (list cores `LG`, `AliveG`, function ids, `Memo` tables) are atomic as soon as the process has more than one thread, for the same reason as the VM (+15-42%). Before any worker thread exists:

1. Move every `std::shared_ptr` in the runtime to `sp<T>` (`_S_single`) or to the intrusive cell, and audit by `grep -c std::shared_ptr include/ylang/strict_rt.hpp` reaching 0 outside `mksp`-based aliases (a CI grep gate).
2. Shared (frozen) list/dict storage uses the F1 bit as well, so frozen containers never hold `sp`.
3. Start worker threads lazily (2.7). A program that never spawns stays single-threaded, so even a stray `std::shared_ptr` stays non-atomic there.

`YS_ATOMIC_RC` (every count atomic, whole program) already exists as a build switch and is the safe fallback for a first multi-worker build: slower, correct, and a way to run TSan before F1 exists (7.2). Its cost has not been measured on native benchmarks; the plan measures it first because it also tells how much F1 can win.

**Destruction.** A shared node's last release may happen on any worker. Rule: it is freed on the releasing worker (its slab, 2.8). Frozen graphs are hook-free (B7) and acyclic (B9), so the free is a plain walk, using the existing iterative destroy for deep chains. Instances with `__destruct__` cannot be frozen, so no user code runs on an arbitrary worker at a shared release.

**Result transfer** (join): the task's result is walked once; non-shared nodes it holds alone move (the count is not touched, ownership transfers with the release/acquire of `JoinState`'s `done` flag), shared parts keep their atomic counts.

### 2.7 Start-up: lazy threads

`run(root)` today runs the root on the calling thread. 1.1: `run` starts as one worker (the calling thread, which is the main thread). Extra workers (N-1 threads) are created on the first moment two tasks are runnable at once (first `spawn` that leaves work in the deque after the parent blocks or runs a budget expiry), or on the first `Thread.start`. A program that spawns nothing, or a program that spawns and joins one task at a time, never becomes multi-threaded, so no cost for the 1.0 programs and no atomic `std::shared_ptr` fallout from a stray thread.
Flag `--workers=N` (default: `std::thread::hardware_concurrency()`, capped at 64), `--workers=1` never starts a thread. Under `--deterministic`, always 1.

### 2.8 Memory allocator

Needs: the object slab (`ys::slab`, per size class free lists) and task records/stacks (2.1).

* **Slab: per worker, thread-local free lists, with a remote-free path.** `heads[]` becomes `Worker::heads[]`, reached through `worker()` (2.5 item 1; in the hot allocation path a `thread_local` array is one `%fs`-relative address, which is the cheapest option and is safe here because `alloc/release` contain no switch point). A block carved by worker A and freed by worker B (a task that migrated, or a shared node released elsewhere) is pushed to B's own list: memory moves between workers' lists, which is correct for a size-class free-list allocator (no header, no ownership) and costs nothing. The risk is imbalance: a producer worker that allocates and a consumer worker that frees makes the consumer's list grow while the producer carves new blocks. Mitigation: when a worker's free list of a class exceeds a threshold (say 4096 nodes), return half to a global per-class list in a batch; a worker whose list is empty takes a batch from the global list before carving a fresh block.
  The mimalloc-style per-page owner with an atomic remote list (design 12.2 text) is stronger on this but needs a page header and a lookup per free (page from address), which the headerless slab deliberately avoided. Not recommended for 1.1; revisit if the producer/consumer imbalance shows in benchmarks (7.3).
* **Large allocations** (> 256 B) go to the C allocator: glibc malloc uses per-thread arenas and is acceptable. Options measured later: jemalloc/mimalloc as an optional link (not a dependency by default, owner rule: no new dependency for a few lines of gain).
* **Sanitizer builds** already switch the slab off (`YS_SLAB 0`), which keeps TSan runs meaningful (7.2).
* **Task stacks**: slots stay `mmap`ed chunks; magazines as in 2.1; hot_keep (`Pool::hot_keep` 1024) becomes per worker.

## 3. Determinism

`--deterministic=SEED[..SEED2]` forces `workers = 1` (design 12.1 rule, unchanged): the seeded run-queue pick, the virtual clock, the 1/4 switch chance at sync points, and the per-task seeded `Random` are the same code as today. The deterministic path uses the single-worker `loop()` unchanged; `pick()` and `idle_wait()` keep their `S.det` branches. The workers start-up of 2.7 is skipped, so no thread exists and no count is atomic.

What this means for users: a bug that needs real parallelism (a data race on a sync type's implementation, a memory-order bug) cannot be reproduced by a seed. The user-level races that matter in y-- (a lost update through a Mutex-less shared `Atomic` pattern, an ordering assumption between tasks) are scheduling races and are found by seeds: that is the design's claim (12.1) and stays. `--workers=N` with `N>1` and `--deterministic` together is an error with a message ("--deterministic runs one worker").

Output reproducibility without the flag: not promised, as in 1.0 ("the order tasks complete is not defined").

## 4. New features

All follow the existing capture/transfer rules (`docs/concurrency.md`). Error text style follows the 1.0 errors (`ymm explain NAME`); texts below are provisional.

### 4.1 `RwLock[T]`

```
let rw = RwLock[dict[str, int]]({})
let r = rw.read()            ~ @const guard: many readers at once; unlocks at scope end
let w = rw.write()           ~ @ guard: exclusive
```
* `read()` gives the same kind of guard as `Mutex.lock()` (a reference that dies at scope exit and cannot be captured), `@const` so a write through it is a compile-time (strict) or `ConstError` (dynamic) error.
* Writer preference: a reader that arrives while a writer waits queues behind it (design 12.4), so writers do not starve. Hand-off like `Mutex`: no barging.
* No upgrade/downgrade in 1.1 (`read()` then `write()` in the same task is a `DeadlockError`, found by the existing holder walk; the message says "use write() from the start"). Upgrade is the classic deadlock source and a reader count of 1 can race. Option for later.
* Implementation: one state word (writer bit, reader count) plus an intrusive wait list under the lock's own spin lock; waiters park the task (never the worker). Works at one worker unchanged (the 1.0 `Mutex` code path is the model).
* Errors: `DeadlockError` for the cycle cases, `CancelledError` while waiting, `TransferError` if captured by value (it is a sync type: `@rw` is the capture).
* The shared-bit rule (2.6): the lock object is a sync object with atomic count; the protected `T` is a local object owned by the lock, reachable from the guard's holder only. Because `read()` guards are `@const` views and readers run on several workers at once, the value inside must not carry hidden mutation on reads (rule B8: lazy caches such as string hash caches or dict iteration counters). Native: audit the const paths of `List`/`Dict`/`Str` for lazy state (checklist item in 7.1). So `RwLock[T]` of a value with such state either uses atomic/relaxed caches or is limited; the audit decides (open point, section 8 Q6).

### 4.2 `Task.each`, `Task.map`, `Task.fold`

Syntax and semantics are those of design 10.8 and 12.5, unchanged; 1.1 only implements them:

```
let squares = Task.map(items, define lambda function<<>>(x: int) -> int: { return x * x })
Task.each(items, define lambda function<<@hits>>(x: int): { hits.add(x) })
let total = Task.fold(items, 0, define lambda function<<@const w>>(acc: int, x: int) -> int: { return acc + x * w },
                              define lambda function<<>>(a: int, b: int) -> int: { return a + b })
```
* Blocking call, a join point; a failing element cancels the rest and raises the first error (by index), the others in an `AggregateError` (as scope exit, design 12.6).
* `items`: frozen or scalar list used as it is; otherwise freeze-copied once (strict note: "'items' is deeply copied for Task.each; make it 'let const' to share it").
* Lazy splitting: one task owns the range `[lo,hi)`; when a worker is idle (the `searching` count of 2.3 is non-zero) the running range task splits off the upper half as a new task onto its deque (a thief takes it). Grain: stop splitting below `max(1, n / (8 * workers))` elements. The check of "is anyone idle" is one relaxed load per `grain` elements. A million items cost O(workers x log n) splits, as designed.
* `fold`: the combine function must be associative (documented; the result for a non-associative function depends on the split and is not an error). `map` results are written into a preallocated result list by index: each index is written by one range task (disjoint), published at the join (release/acquire), so no lock.
* Order guarantee: `map` result in index order; `each` and the folding order unspecified. Under `--deterministic` the splits happen at the seeded sync points and the result is reproducible.
* At one worker it is a plain loop plus the same checks: same results, no tasks created (a cost of the capture/transfer checks only).

### 4.3 Priorities, with inheritance

Syntax (owner answer 10.10 (f)): `spawn<<...>> at high: { ... }`, `spawn work(5) at low`. Levels `low`, `normal` (default), `high`. A child starts with its parent's base level. A priority orders runnable tasks only; it never preempts the running task except at its normal budget yield.

* Scheduler: three deques per worker (2.1). A boosted task is re-queued at its new level; stale entries are skipped by a per-task `queue_epoch` check at dequeue.
* Inheritance on `Mutex`, `RwLock` (writer and reader holders) and `join`: the exact rule is design 12.4 (counts of waiters per level, transitive walk, lowering at unlock/cancel/timeout, the same walk detects deadlock). With workers the walk takes at most two locks hand over hand (a lock's waiter list and a task's inheritance counters), ordered by address, restarting if the chain changed. That is the discipline of 12.4 "Synchronisation of the bookkeeping".
* Channels have no holder: no inheritance (documented).
* Honest limit: priority is per worker queue plus a global tick, so with N workers a `high` task can wait while all workers run long `normal` tasks until their next budget yield: a latency of at most one budget (10,000 loop turns). There is no preemption inside a native call or FFI call.
* Debug: `Task.effective_priority()` only under `--debug-sched` (design 12.4).

### 4.4 `Thread.start`

```
let t = Thread.start(worker_main, config)     ~ a function call: arguments are transferred like spawn's
let t2 = Thread.start<<@const table, jobs>>: { ... }   ~ a body with a capture list
println(t.join())
```
* An OS thread that is not a worker: it runs one task context (a root task with its own stack and, in the VM, its own `TaskCtx`) and may itself `spawn` (children go to the pool); join at scope exit like any handle. Transfer rules and the four crossing points (design R2) apply: captures/arguments copied or shared-if-frozen, the result transferred at `join()`.
* Why it exists: thread-affine foreign code. Decision from `docs/ffi-proposal.md` (section 4, question 10): in 1.0 callbacks run only on the thread that called the foreign function; thread-affine libraries (an OpenGL context, a GUI toolkit) run on the main thread. With workers a task may migrate, so an FFI call from a task would no longer be on a fixed thread. Rule for 1.1: **a library handle opened inside a `Thread.start` thread is pinned to it** (a handle used from another thread raises `ThreadAffinityError` naming the opening thread, like `FileStream` is task-local); the main thread is also a pin target. A task that calls an FFI function that is marked thread-affine (attribute `main_thread` is reserved in the FFI proposal) is, for the call, run on the owner thread: v1 gives only the error, not the hand-off.
* Callbacks from the library's own threads (audio): still unsupported in 1.1 (the FFI abort message stays). A `Thread.start` thread may register callbacks that run on that thread (the FFI proposal's stated plan), the minimum needed for a game loop; that is FFI work, listed as a dependency.
* Cost and counts: the first `Thread.start` makes the process multi-threaded, so all `std::shared_ptr` counts become atomic (2.6). The VM must therefore refuse or document it (section 5): VM `Thread.start` is the one place where the "no helper thread" rule of proposal 9.4 item 4 is broken on purpose.
* Cancellation: `t.cancel()` sets the flag; the thread's task gets `CancelledError` at its next wait or loop back-edge. Blocking foreign calls are not interrupted (documented as for tasks).
* Deadlock: a live `Thread` is an external waker, so quiescence does not fire while one exists (design 10.4).

### 4.5 `cancel_after`

```
let t = spawn work()
t.cancel_after(2.5)                ~ seconds, float; the task gets CancelledError after 2.5 s (a timer on the worker, not a task)
```
* `t.cancel_after(s)` arms (or re-arms, or with `0`/`None` clears) one timer; when it fires it does what `t.cancel()` does (sticky `CancelledError`, children cancelled, cleanup grace 5 s). A task that ends first disarms the timer. A negative or NaN value is a `ValueError`.
* Where the timer lives: the worker that the target currently waits on or runs on is not stable. Rule: the timer lives on the worker that called `cancel_after`; when it fires it calls `cancel()` on the target (which wakes it from wherever it waits: the cancel path already handles any wait list). Under `--deterministic` it is on the virtual clock.
* Deadline form for scopes (`spawn ... within 2.5`) is not proposed: `cancel_after` composes with the handle, and the owner's 1.0 scope model stays small.
* Errors: the joiner sees the task's `CancelledError` only per the 1.0 rule (a cancelled task joined by a non-cancelled parent adds a `CancelledError` entry to the aggregate for cancels that came from outside); so a timeout is visible. Open point (Q7 in section 8): a distinct `TimeoutError` subclass of `CancelledError` so `catch TimeoutError` can tell a deadline from a manual cancel.

## 5. The VM question (Q7)

Facts: the VM is one huge computed-goto function over `Value`s that hold `std::shared_ptr`; code objects carry caches (`Chunk::globalCache`, `attrCache`, call caches, quickened bytecode; `g_classEpoch`, `g_envShape`; hidden mutation in `FunctionObject`); the VM's tasks are coroutines on one thread (`src/conc.cpp`); the collector marks from every task's roots with one list (proposal 11 item 1, 9.4). Phase 1 measured that one extra thread costs 15-42% on 9 of 17 benchmarks (loops that copy no handle: -0.2..+3.6%).

Options:

* **V1. Stay single worker (recommended for 1.1).** VM tasks are concurrency (interleaving, timers, I/O waits on one thread), not parallelism. Parallel speed comes from `ymm -t` native. The VM keeps its deterministic role (it is the reference for `--deterministic` and for the conformance suite). `Thread.start` and `Task.each` work at one worker (the latter as a plain loop; `Thread.start` section below).
  * `Thread.start` in the VM: three sub-options. (a) not available in the VM ("`Thread.start` needs a native build, `ymm -t`"); (b) available, run as a coroutine on the one worker (no thread; correct for everything except blocking foreign calls, which stall every task); (c) a real thread with its own VM state, paying atomic counts for the rest of the process. Recommendation (b) with a documented note. (c) is V2.
  * Cost of V1: the VM never uses more than one core. That is the status quo and the 1.0 promise.
* **V2. GIL-free multi-worker VM with frozen sharing.** Per-worker VM state, atomic counts, locked or per-worker code caches, per-task collector lists with relink at transfer, a frozen guard on every mutating path. Cost on the phase 1 numbers: the VM's counts would be atomic for every `Value` copy once a thread exists (+15-42% on 9 of 17 benchmarks for programs that use workers, and the 1.0 gate of design 12.2 is "at most 10%", which fails on 9 of 17). A shared-bit scheme (as native F1) cannot be added to `Value` cheaply because `Value` holds a `std::shared_ptr` whose count is in the library; changing `Value`'s handle to an intrusive count touches every file of the interpreter. Effort: design 12.2 lists 10-15 sessions plus the `Value` change (estimate 15-25 sessions total, high risk, in the interpreter's hottest paths), for a runtime whose owner priority is "stable VM, transpiler first". Benefit: parallel speed in the VM, which `-t` already gives.
  * The lighter V2' (opt-in `--workers=N` for VM, atomic counts accepted, with the cost only for programs that ask) is the variant that fits the owner's earlier "opt-in with a 10% gate" answer in 12.10: with a gate of 10% on the benchmark set at `workers=1` (no cost: no thread), and a documented slowdown at `workers>1`. It still needs every shared-state item above (about 10-15 sessions) and carries the high risk: caches, the collector and the re-entrant `run()` sites are the hard part, not the counts.
* **V3. Process-based parallelism.** `ymm` starts N worker processes (fork/exec), tasks that are `Task.each`/`spawn ... at process` run there; values cross through serialisation over pipes or shared memory (the `serialization.hpp` format exists). Counts stay non-atomic (each process is single-threaded), no shared mutable VM state at all, TSan not needed. Costs: a transfer is always a serialise/deserialise, not a copy or a shared frozen graph (frozen sharing needs shared memory with a rebuilt object graph: out of reach); closures and objects with classes defined in the program need the program loaded in each worker (fine, same file) but identity (`===`) of shared things cannot survive; `Mutex`, `Atomic`, `Channel` across processes become IPC objects with other cost models. It gives parallelism with zero risk to the interpreter's hot paths but a different, weaker semantics (no frozen sharing, no `@const`). Only useful as a library feature (`Process.pool(n)`) rather than as the meaning of `spawn`. Not recommended for 1.1; it also overlaps with the owner's process libraries (`Os`).

Recommendation: **V1 for 1.1, and decide V2' only after the native F1 gate and TSan numbers exist (7.3), with the VM numbers of phase 1 as the baseline.** Reasons: (1) the VM's parallel speed is the one feature whose cost lands on every user's single-threaded performance if done wrong (a count policy change), and the owner's rule is stable VM first; (2) native multi-worker will run the same programs (the conformance suite is shared) and gives the parallel speed; (3) the phase 1 data show the count cost only with a second thread, so V1 keeps the 1.0 numbers exactly; (4) everything the VM would need for V2 (per-task collector lists, per-worker caches, the frozen guard) is also needed by `Thread.start` in the VM, so deferring loses nothing that is not deferred anyway. The decision point: if native numbers show F1 costs under 1% and the atomic-VM variant measures under 15% on a realistic worker program (not a microbenchmark of `field_read`), reopen V2'.

## 6. Windows and macOS

Today: native runtime Linux x86-64 only (`task_rt.hpp` `#error`s elsewhere; `src/ctx_switch_x86_64.S`, an arm64 `src/ctx_switch_aarch64.S` assembled but never run); the VM uses ucontext on POSIX and fibers on Windows (`src/conc.cpp`, untested on both, proposal 11 / `docs/concurrency.md` "Not yet").

| platform | context switch | threads / parking | timers, I/O | notes |
|---|---|---|---|---|
| Linux x86-64 | hand asm (done) | pthread, `eventfd` + epoll | timerfd + epoll (done) | baseline |
| Linux arm64 | `ctx_switch_aarch64.S` (written; save x19-x30, d8-d15, sp) | same | same | needs a run on real hardware or QEMU user mode (CI job); also `__cxa_get_globals` layout and the TLS-cache hazard are identical |
| macOS arm64/x86-64 | the same asm with Mach-O symbol names (`_ys_ctx_switch`), or `ucontext` (deprecated, works; `swapcontext` costs a signal-mask syscall, about 300 ns) | pthread; `kqueue` replaces epoll+eventfd (`EVFILT_USER` for wake, `EVFILT_TIMER`) | kqueue | arm64 needs the pointer-auth-safe asm, the shadow stack is not an issue for user code; stack guard via `mmap` the same; `sigaltstack` per thread the same |
| Windows x64 (MSVC) | fibers (`ConvertThreadToFiber`, `SwitchToFiber`, 200-400 ns), or hand asm for the Win64 ABI (rdi/rsi/xmm6-15 saved; plus the TIB fields StackBase/StackLimit/ExceptionList, the known trap) | `std::thread` + `WaitOnAddress`/condition variable | IOCP (one per runtime, tasks parked on overlapped operations) or `WaitForMultipleObjects`; timers via a waitable timer or a timer queue | MSVC STL `shared_ptr` is always atomic (proposal 9.3), so `_S_single` has no equivalent: Windows native either uses an intrusive count for everything, or accepts atomic counts there. C++ exceptions across fibers are fine (the SEH chain is per fiber) but the runtime must save/restore nothing the fiber API does not. |

Rule 1.1: Linux x86-64 native multi-worker ships first. macOS arm64 second (assembly exists in spirit, kqueue port is the work: estimate 4-6 sessions). Windows third and only with fibers, with the count policy question settled first (the intrusive count work in native `sp<T>`, estimate 5-8 sessions). Platforms without native tasks keep VM tasks, one worker (proposal Q12, option C). A CI matrix row for each platform is part of "done".

## 7. Test plan, benchmarks, phases

### 7.1 Conformance and stress

* The 44 programs of `tests/concurrency/` run with `--workers=1` (as today, and `--deterministic`) and with `--workers=2,4,16` on native (`ymm -t`) where the output is order-independent; the runner learns a header `~ workers: any` for programs whose expected output does not depend on completion order (most do, since they join in order).
* New programs: `rwlock_*` (readers parallel, writer exclusive, writer preference, upgrade deadlock text), `each_map_fold_*` (result equality against a plain loop, a throwing element, nested `Task.each`, a frozen items list, a mutable list copied), `priority_*` (the inheritance chain test of design 12.4), `thread_start_*`, `cancel_after_*`.
* Stress (native): 10M tasks spawn/join across 8 workers with leak counting (a counting allocator); a frozen graph shared by 8 tasks, 10M copy/drop each, every node freed once; a producer/consumer channel pair on different workers with a million messages; steal storms (one worker spawns 1M tasks, the others only steal); timers (100k sleepers with 1 ms deadlines) across workers; cancel storms; a task that throws across a yield while stolen (2.5 item 3).
* Lints as tests: no `thread_local` in the runtime headers outside `worker()`; no `std::shared_ptr` in `strict_rt.hpp` outside the `sp` aliases (2.6).
* Schedule fuzzer for the runtime's own atomics (loom-style): the Chase-Lev deque, the park/wake counters, the `RwLock` state word, the shared-count `dec`, run with randomised yields (`sched_yield` injected at atomic operations) under TSan.

### 7.2 TSan

TSan was skipped in phase 3 because there was one worker thread. With workers it becomes meaningful and is a merge gate: native build with `-fsanitize=thread` (slab off, `YS_SLAB 0` is already automatic; fiber annotations `__tsan_create_fiber/switch_to_fiber` mirror the ASan ones already in `src/task_rt.cpp`) on the whole conformance and stress set at 2, 4, 16 workers. First TSan runs use `YS_ATOMIC_RC` (all counts atomic) to separate runtime races from count-policy errors; then F1. ASan+UBSan stay in CI as today.

### 7.3 Benchmarks (what is measured before anything is promised)

1. **B0, gate before the work**: `YS_ATOMIC_RC` versus default on the native benchmark set (`tests/bench` programs through `ymm -t`, strict): the all-atomic cost, one thread, per benchmark. Decides how much F1 must win (and whether a quick "atomic everywhere" first release is tolerable).
2. **B1, F1 gate**: the shared bit branch on the native benchmark set at one worker (no thread): at most 1% (design 10.10 (e)). Instructions via `perf stat` (exact), cycles as the secondary with the 3% noise caveat of proposal 9.3.
3. **B2, scaling**: CPU-bound fork-join (parallel fib 40 with a cutoff, `Task.map` over 10M ints, a quicksort), object-heavy (build and sum a tree per task), channel pipeline, mutex-contended counter, with 1,2,4,8,12 workers; report speedup and efficiency; compare against the same program with `std::thread` + a hand pool in C++ (the design 5.7 claim) and, if installed, Go.
4. **B3, overhead at one worker**: the 1.0 numbers of proposal 10 must not regress: 18.8 ns switch, 37.6 ns yield, 100 ns spawn+join, 4.1 KB per blocked task, 103 ns channel round trip, 1.3 ns per `task_tick` loop turn (the atomic `queue` work may cost; budget: +10% on spawn+join, 0 on the switch).
5. **B4, idle cost**: wake latency of a parked worker; CPU use of an idle program (must be 0%); 100k sleeping tasks.
6. **B5, allocator**: producer worker allocating, consumer freeing 10M instances; slab per-worker versus glibc malloc; magazine hit rates.
All measured on the dev machine with `taskset`/load caveats of proposal 9.3: instruction counts exact, cycles +-3%; scaling numbers reported with the load average.

### 7.4 Phased plan, effort, risks

Effort in work sessions (one session = one focused day of the agent loop; ranges include tests and review).

| phase | content | sessions | risk |
|---|---|---|---|
| M0 | Benchmarks B0, B1 prototype (F1 bit in a branch), `std::shared_ptr` audit list, TSan on the existing single-worker runtime (fiber annotations) | 3-4 | M: B0/B1 may say "stop, fallback to scoped borrows" |
| M1 | Remove `thread_local` and `std::shared_ptr` hazards in `strict_rt.hpp` (TaskLocal, `sp`), per-worker slab with batch return, CI greps | 4-6 | M: touches generated code and the ABI marker; native test manifest must stay at 2430/2446 |
| M2 | Runtime: Worker struct, per-worker deques, inject queue, stealing, parking, lazy thread start, per-worker timers/epoll, quiescence, per-thread sigaltstack, magazines; sync types thread-safe (Channel, WaitList, JoinState, Mutex, Atomic, select ordering by address) | 10-14 | H: lost wakeups, deadlock-detection races, TLS caching; mitigated by fuzzer and TSan |
| M3 | F1: freeze walk, shared bit, B7-B9 checks, frozen guard on mutating paths, shared-node release rules | 6-8 | H: every container/instance mutator must test the guard (a missed path is a race, not an error) |
| M4 | Language: `RwLock`, `Task.each/map/fold` with lazy splitting, priorities + inheritance, `cancel_after`, `--workers` | 8-10 | M |
| M5 | `Thread.start` (native), thread affinity for FFI handles (depends on the FFI work) | 3-4 | M |
| M6 | Benchmarks B2-B5, tuning (spin counts, steal policy), docs, book chapter update | 3-4 | L |
| M7 | macOS arm64 port (kqueue, asm), arm64 Linux run | 4-6 | M |
| M8 | Windows (fibers, IOCP, count policy) | 8-12 | H |
| V | VM: only the V1 items (`Thread.start` as coroutine, `Task.each` loop, `RwLock`, priorities, `cancel_after` at one worker, all trivially race-free) | 6-8 | L |

Native Linux 1.1 core (M0-M6): about 37-50 sessions. Plus V: about 6-8. macOS and Windows: later.
Top risks: (1) F1 gate fails and the fallback loses the reply-channel pattern; (2) a mutating path missing the frozen guard silently races (mitigation: the guard is also a `ConstError` in debug builds, TSan on stress, a grep gate listing every mutator); (3) hidden mutation in "immutable" runtime objects under `RwLock` readers and frozen graphs (B8 audit); (4) lost wakeups in the parking protocol; (5) TLS caching across migration (2.5); (6) the atomic `std::shared_ptr` fallout of the first thread (2.6); (7) `thread_local` assumptions in libraries (a native library that uses `thread_local` must declare itself thread-affine; part of the library ABI notes); (8) OS limits: a guard page per slot uses one VMA each and `vm.max_map_count` limits it (the existing 20000 guarded slots cap holds per process, not per worker).

## 8. OWNER QUESTIONS

Each question is self-contained. Answer by dialog.

**Q1. Order and scope of 1.1: native first, which features first?**
Context: 1.1 has a runtime part (workers, stealing, atomic frozen counts) and a language part (`RwLock`, `Task.each/map/fold`, priorities, `cancel_after`, `Thread.start`). Most of the language part can be built and tested at one worker (trivially race-free, deterministic) before workers exist.
Options: (A) runtime first (M0-M3), then the language part on top; (B) language part first at one worker in both VM and native (M4 items), workers after; (C) both in parallel by two sessions.
Recommendation: B for `RwLock`, `cancel_after`, priorities (they fix the API and semantics early, as `Mutex`/`Atomic` did in 1.0), A for the rest; `Task.each` is written with lazy splitting but works as a loop first.

**Q2. The atomic-count strategy for frozen shared objects (native).**
Context: section 2.6. Local objects keep plain counts. Frozen graphs and sync objects need atomic counts. Option F1 puts a `shared` bit in the count word (one branch on each count change); F2 uses a separate pointer type (no branch, two representations); the old fallback is scoped borrows only (no atomics, no channel sharing). Also: the 22 plain `std::shared_ptr` uses in `strict_rt.hpp` become atomic once a thread exists and must be moved first.
Options: F1 with the 1% gate (the owner's 2026-12-16 answer), F2, fallback.
Recommendation: measure B0 and B1 first (M0), then F1; take the fallback only if the gate fails.

**Q3. Is a first release with all counts atomic (`YS_ATOMIC_RC`) acceptable if F1 is late?**
Context: `YS_ATOMIC_RC` already exists and is correct. It slows programs that use workers (not yet measured natively; the VM's equivalent was 15-42% on object-heavy code), and programs that never spawn would stay single-threaded and non-atomic under lazy start (2.7), so only parallel programs pay.
Options: (A) yes, ship an "experimental parallel" mode this way if F1 slips, with the cost documented; (B) no, parallel is released only with F1.
Recommendation: A as an internal milestone for TSan (7.2), B for the release (parallel programs that run slower than one worker would be an embarrassing first impression).

**Q4. Default worker count.**
Context: `--workers=N`. Lazy start (2.7) means a program only gets threads when two tasks are runnable.
Options: (A) number of hardware threads (like Go/Tokio); (B) half of them; (C) 1 unless `--workers` or `Thread.start` is used (parallelism opt-in).
Recommendation: A for native (the lazy start protects single-task programs), and `--workers=1` always for the VM and `--deterministic`.

**Q5. VM multi-worker (the Q7 follow-up).**
Context: section 5. Phase 1: any thread costs the VM 15-42% on object-heavy code. Options: V1 stay single worker; V2' opt-in multi-worker VM with atomic counts (10-15 sessions, high risk, slows programs that use it); V3 process-based pool as a library.
Recommendation: V1 for 1.1, revisit V2' after native numbers; V3 not now. Related sub-question: `Thread.start` in the VM as (a) refused, (b) coroutine on the one worker (recommended), (c) real thread with atomic counts.

**Q6. `RwLock` readers and hidden mutation.**
Context: 4.1. Readers run in parallel on several workers; a read must not write (lazy caches such as string hashes, dict iteration counters, `FunctionObject` flags). Native code may have such state.
Options: (A) audit and make those caches atomic or eager (clean semantics, some work and a small cost); (B) `RwLock[T]` allowed only for `T` built from a checked list of types (scalars, plain lists/dicts/instances of those) and a compile error otherwise; (C) no `RwLock` until the audit is done.
Recommendation: A, with the audit as a checklist in M1; B as the strict-mode backstop.

**Q7. Timeouts: a distinct `TimeoutError`?**
Context: 4.5. `cancel_after` ends a task with `CancelledError`, which is the same error as a manual `cancel()`.
Options: (A) one `CancelledError`; (B) `TimeoutError` as a subclass of `CancelledError` (still not an `Error`), so `catch TimeoutError` distinguishes it and `catch CancelledError` catches both; (C) also a `with_timeout` scope helper.
Recommendation: B, no C.

**Q8. Priority levels and syntax.**
Context: 4.3. Design 10.6 gives three named levels with the `at` syntax and inheritance; the latency limit with N workers is one budget (about 10,000 loop turns), with no preemption inside a call.
Options: (A) as designed (low, normal, high, `at high`); (B) add `realtime` handled by a dedicated worker; (C) a numeric priority.
Recommendation: A. Say "no" to B and C until a use case exists.

**Q9. `Thread.start` and FFI thread affinity.**
Context: 4.4. FFI v1: callbacks only on the calling thread, thread-affine libraries on the main thread. With workers tasks migrate. Proposed 1.1 rule: a library handle is pinned to the thread that opened it; use from another thread is `ThreadAffinityError`; `Thread.start` is how a program gets a second pinned thread.
Options: (A) that rule, no automatic hand-off; (B) also a hand-off (the FFI call is run on the owner thread and the task waits: more machinery, helps GUI/GL code called from tasks); (C) library calls make the task non-migratable (pinned to its worker).
Recommendation: A, C as the cheap fallback if (A) proves awkward (C pins a task to one worker while it holds a handle: simple, and it keeps the task's calls on one thread).

**Q10. Order of platform work after Linux x86-64.**
Context: section 6. Options: (A) Linux arm64, macOS arm64, then Windows; (B) Windows first; (C) only Linux native, other platforms keep VM tasks.
Recommendation: A, with Windows only after the count-policy decision for MSVC (its STL counts are always atomic, so native Windows is slower by construction unless counts become intrusive).

**Q11. TSan as a merge gate.**
Context: 7.2. A TSan job doubles CI time for the concurrency suite. Options: (A) required on every change to `task_rt`, `strict_rt` and `tests/concurrency` (via `scripts/checks_for_change.sh`); (B) nightly only; (C) manual.
Recommendation: A for the runtime files, B for the rest.

### Decided 2026-12-20

Owner answers (dialog 2026-12-20) to the questions above:

* **Q1.** API features first, at one worker (option B for all of them, not only `RwLock`, `cancel_after` and priorities). Done in the VM: see the status line at the top.
* **Q2.** Measure first (B0, B1), then the shared-bit reference count (F1); the scoped-borrow fallback only if the 1% gate fails.
* **Q3.** A first release with all counts atomic (`YS_ATOMIC_RC`) is an internal milestone only (for TSan), not a release.
* **Q4.** Workers = hardware threads for native; `--workers=1` always for the VM and under `--deterministic`.
* **Q5.** The VM stays single worker. `Thread.start` in the VM is a coroutine on the one worker (option b).
* **Q6.** `RwLock` and hidden mutation: audit the read paths (list in `docs/concurrency.md`, "Read paths and hidden mutation"), fix what is cheap, and the strict checker refuses writes through a read guard as a backstop (S0057 `read-guard-write`).
* **Q7.** `cancel_after` ends the task with a subclass of `CancelledError` (still not an `Error`). **Name deviation:** the question called it `TimeoutError`, but `TimeoutError` already exists as an ordinary `Error` (`RuntimeError` child, raised by Channel `send`/`recv`/`select`/join timeouts, error code -3520000), and it cannot also be a `CancelledError`. The new class is `DeadlineError` (code -3590000, appended at the end of the table so no code shifts). If the owner wants the name `TimeoutError` for it, the channel timeouts would have to change name first: not done.
* **Q8.** Priorities `low`, `normal`, `high` with inheritance (A). No `realtime`, no numbers.
* **Q9.** FFI library handles are pinned to the thread that opened them, `ThreadAffinityError` on another thread (A); no hand-off. Not built: the VM has no FFI handles yet (hook and TODO in `spawnImpl`).
* **Q10.** Platform order after Linux x86-64: Linux arm64, macOS arm64, Windows.
* **Q11.** TSan is required for changes to the runtime files (`task_rt`, `strict_rt`, `tests/concurrency` via `scripts/checks_for_change.sh`).

Implementation notes (VM, one worker), differences from the text of section 4:
* Priority queues: three FIFO deques in the scheduler; inheritance is recomputed from the wait graph at every change (`prioRaise` / `prioRecompute` in `src/conc.cpp`), only in a program that spawned a non-normal task (`Sched::prioUsed`). The effective level is a pure function of the wait graph as in 12.4; the per-level counters are not kept (the one-worker scan is simple and rare). The aging tick is 61.
* Lock hand-off stays FIFO (not by priority); the boost makes the holder run, not the waiter first in line.
* `Task.each/map/fold` are a loop in the caller: no helper tasks, no splitting, `fold`'s combine function is checked and not called, the strict "deeply copied" note is not written.
* `RwLock` deadlock detection walks the wait graph depth first with the reader set of a lock as edges (also used by `Mutex` and `join` now).
