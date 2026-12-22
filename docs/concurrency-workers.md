# Native multi-worker task runtime (design)

Status: design of 2026-12-20 (owner GO for the multi-worker native runtime, D177). Scope: `ymm -t` programs of `#mode=strict` on Linux x86-64
(and the other native-task platforms through the same code). The VM stays single worker. Read `docs/concurrency.md` ("Native tasks", "Concurrency 1.2")
and `docs/longtail.md` ("Concurrency 1.2") first; this file says what changes.

## 1. Rulings that bind the design

* workers = hardware threads by default; `--workers N` (compile time, baked in) / `YMM_WORKERS=N` or `YS_TASK_FLAGS=workers=N` (run time) override;
  `--deterministic` forces 1 worker and stays reproducible (the seeded run queue and the virtual clock are untouched by this work).
* Semantics equal the single-worker VM for every program that is deterministic there. Data races are excluded by the transfer rules: only `Mutex`, `RwLock`,
  `Atomic`, `Channel`, `Task` handles and `let const` values cross between tasks; everything else is copied (or moved from a value nobody else holds).
* Refcount: measure; a shared-bit count; all-atomic is an internal milestone only. TSan clean for the runtime files. FFI handles pinned to the opening thread.
  A program without `spawn` must not get slower.

## 2. Core idea: tasks are pinned to the worker that starts them

A task runs its whole life on ONE worker thread. It can be placed on any worker *before it first runs* (spawn placement, stealing of tasks that have not started),
and it is woken on its own worker afterwards (a wake from another worker puts it in that worker's inbox). Consequences:

1. Everything the runtime keeps "per task, saved at a switch" (strict_rt's `depth`, `stack_floor`, try registrations, scope marks, `disp_depth`, `nest_depth`, `hk_stack`,
   `OeqGuard::active`) simply becomes `thread_local` plus the existing enter/leave hooks, which already swap them between the tasks of one worker. No compiler
   hazard of a cached TLS address across a migrating switch (that is what free migration of stackful tasks would cost: every `thread_local` access in every
   inlined function would be suspect). The price is that a ready task cannot move to an idle worker: balance comes from placement at spawn and from stealing
   tasks that have not started. Work that is spawned as many independent tasks (parallel map, worker pools, pipelines) balances; one long task that blocks on a worker
   with a busy queue waits its turn there. Documented limit, revisit with migration only if a measurement asks for it.
2. Values do not move between workers except by the transfer rules: the refcounts of ordinary values (`sp`, `op`, cells) stay non-atomic. They are touched by one
   worker at a time (a result or a message is handed over under the scheduler lock, which orders the accesses). The shared-bit scheme the owner asked for is
   therefore only needed for what is *shared*: runtime handles (section 6) and `let const` data, which natively is **copied per task** (a `@const` capture of
   a list is a deep copy: unobservable because the value is const; costs memory for huge constants; shared-bit sharing is the follow-up).
3. Registries that assume one thread (objects with destructors, the cycle collector, the slab pool, the GC counters, the VM bridge) are per worker or gated (section 5).

## 3. Scheduler

Per worker (`Worker`, thread-local pointer): run queues (low / normal / high, taken high first, every 61st decision from the lowest, as now), timers and deadlines
(`std::map`), an `epoll` set (or the `poll(2)` list in `YS_IO_POLL`) with an eventfd (a pipe in portable mode) that other workers write to for a nudge, its own
stack pool, its live list. The scheduler context (`Sched::ctx`) lives on the worker's own thread stack.

Shared (all under ONE lock, `g_lock`, a `std::mutex` taken only when more than one worker runs): wait lists and everything hanging on them (channel, mutex, rwlock
state, join states), task states (`READY/RUNNING/BLOCKED/...`), the inboxes, the global counters (live tasks, idle workers), the `Info` registry of strict_task_rt
(deadlock search, priority inheritance). User code never runs under the lock; the runtime operations (`send`, `recv`, `lock`, `join`, `select`, `spawn`,
`yield`, timers) take it for their short bookkeeping and release it while a task is parked: `park()` switches to the scheduler, which drops the lock after the
switch completed (so a waker cannot see a half-parked task) and the task takes it again when it resumes. One worker: no lock at all (`g_mt` is false: one load and a
branch per operation, measured).

* **Wake across workers**: `wake(t)` unlinks `t` from its wait list/timer/epoll under the lock and appends it to `t->home` run queue (the home worker is the one that started
  it); if that worker is idle it is nudged through its eventfd.
* **Spawn placement**: round robin over workers starting at the spawner's neighbour, skipping workers whose queue is longer than the shortest by more than a small
  margin (cheap approximation of least loaded). **Stealing (step c)**: a worker with an empty queue takes a task that has not started from another worker's queue
  (priority order kept: a stolen task is taken from the highest non-empty level).
* **Priorities** are per worker queues; inheritance (`set_task_prio`) moves a queued task inside its home worker. Global priority across workers is best effort: a high
  task is preferred on its own worker, and stealing prefers high; documented.
* **Timers, deadlines (`cancel_after`), `sleep`, `block_on_until`**: in the home worker's maps; a worker that sleeps in `epoll_wait` computes its timeout from its own
  timers; changing a timer of a task on another worker (`cancel_after`, cancel) nudges it.
* **I/O poller**: each worker polls the descriptors of its own tasks (`wait_fd`): no shared poller, no thundering herd.
* **Deadlock detection with N workers**: a worker that finds nothing to do takes the lock and checks the whole process: every worker has an empty queue and inbox, no
  timer, no deadline, no I/O waiter, no worker is running a task. Only then does it call the quiesce hook (which wakes the victim with the DeadlockError). A worker that
  is merely idle while another runs a task sleeps; the last one to go idle runs the check. `live == 0` ends all workers.
* **Cancellation**: `cancelled` is an atomic flag (read without the lock by `tick_slow`/`check_cancel`), set under the lock together with the wake. `cancel_all` at the end
  drains every worker's tasks: each worker cancels its own, the root worker waits for `live == 0`.
* **Root and exit**: the root task is task 1 on worker 0 (the process's main thread, on its 1 GB body stack as now). Workers 1..N-1 are `std::thread`s started at `run()` and
  joined when the root is done and every task is reaped.
* **`Thread.start`**: in D177 a task (it may run in parallel with its starter; a long blocking call in it blocks its worker; the owner's ruling of 1.4 replaced this). Since 1.4 (D185) natively an OS thread of its own: section 13. The VM keeps it a task.

## 4. Per-worker, per-task, shared: strict_rt globals

| global | today | with workers |
|---|---|---|
| `g_budget`, `g_stack_limit` (task_rt) | plain globals | `thread_local` (constant initialised `inline`, so access is one `%fs:` load) |
| `ys::depth`, `soft_depth`, `stack_floor`, `try_regs`, `g_scope_top`, `disp_depth`, `nest_depth` | per program, saved per task by the hooks | `thread_local` per worker, still swapped per task by the hooks (the tasks of one worker still share the thread's copy) |
| `hk_stack`, `OeqGuard::active` | already `thread_local` | per worker; a task that blocks inside a `__copy__` / `===` of objects still sees its neighbour's entries (unchanged, documented); objects cannot be task values |
| `g_pend`, `g_disp_line/col`, `g_clone_line/col`, `gPendErr` | globals | `thread_local` (diagnostic positions and a pending warning belong to the running code) |
| slab pool `heads[]` | global free lists | `thread_local`; a block freed on another worker joins that worker's list (memory migrates, never shared) |
| `gc_ticks/gc_limit`, `DReg`/`CReg` registries, `gDseq/gCseq` | global | registries `thread_local` per worker (objects never leave their worker); sequence numbers from one atomic counter so the exit order (newest first) is global; the survivors of a finished worker move to a process list under a lock that `run_exit_destructors` also visits |
| VM bridge (`boot()`, `ys::V`, dict/set/union/vector values) | one interpreter | NOT thread safe: a program whose generated code uses the bridge runs with ONE worker (`ys::tk::run_main(..., mt_ok=false)`, decided by the emitter from the code it produced) |
| `stdout` | `fwrite` | stdio locks per call; `println` builds the line first and writes once (kept) |
| strict_task_rt: `infos()`, `g_dl_secs`, `g_next_id`, `g_rng`, `g_sched` hooks state | globals | under `g_lock` (ids atomic); `g_sched` and `g_first` per worker; `g_rng` per worker |
| `Sched S` of task_rt | one global | `Worker` per thread (`thread_local Worker *W`) + the shared part under `g_lock` |
| stack pool, `in_guard()` | one pool, chunk vector | per worker pool; the chunk table for the SIGSEGV guard check is one process wide append-only array with an atomic count (the handler reads it) |

## 5. Eligibility ("mt_ok")

A native program runs several workers only if everything its generated code can reach is audited. The emitter marks a program `mt_ok` unless its C++ uses the VM bridge
types (`ys::V`, `ys::Dict`, `ys::Set`, `ys::Un`, `ys::Num`, `ys::Vec`, `ys::Fn` values held by the VM, FileStream, bytes, json), bigint (`ys::I` with a heap part), `input()`, or
classes with `__destruct__` / cycle registration. Such a program prints no warning and simply runs on one worker (output identical, no speedup). `--workers N` forced above 1 on a
program that is not `mt_ok` is a note on stderr, not an error. The list shrinks as the runtime is audited (it is the single place to extend).

## 6. Refcounts and memory ordering

* Ordinary values (`sp`, `op`, `CellBox`): non-atomic, unchanged, (pinned tasks + copy at the crossing, section 2). The hand-over of a result/message happens-before its
  use through `g_lock` (release on unlock, acquire on lock).
* Runtime handles (`RcBase::rc`: Channel, Mutex, RwLock, Atomic, Task state): the count is `std::atomic<int>`; `g_mt` false: relaxed load + store (a plain increment), true:
  `fetch_add` relaxed / `fetch_sub` acq_rel. `JoinState::refs` the same. `Handle` copies outside the lock are therefore safe.
* `Atomic[T]` is a `std::atomic<T>` (seq_cst; add/sub by CAS loop for the overflow check) and takes no lock.
* `Mutex[T]`/`RwLock[T]` payload is reached by the holder outside the lock; lock hand-over is the acquire/release pair (`g_lock`).
* `cancelled`, `deadline_hit`, `done` flags read outside the lock are atomics (relaxed for flags that only prompt a slow path under the lock, acquire/release for `done`).
* Measurements decide whether anything more is built: section "Measured" at the end (filled in by the implementation).

## 7. Stack allocation

Per worker pool of slots (`mmap` chunk of 256 slots, guard page, headroom), the chunk table global for the guard check. A task's slot comes from the pool of the worker
that *spawns* it and is returned to the pool of the worker that *reaps* it (slots migrate between pools; chunks stay mapped for the life of the process).
Guard slots (`--guard-slots`, 20000) are one process wide atomic counter. `YS_ASAN` fake-stack handles stay per Ctx.

## 8. Steps

(a) thread_local per-worker state, `Worker` struct, one worker, no behaviour change (perf equal). (b) N workers, `g_lock`, inbox wakes, placement, TSan clean.
(c) stealing of unstarted tasks, per worker idle sleep. (d) refcount: measured, decision below. (e) `--workers`, `YMM_WORKERS`, default hardware threads, `--deterministic` 1.
Stress runner and speedups: `tests/native_rt/stress.sh`, numbers at the end of this file.

## 9. What was built (differences from the plan above)

* `src/task_rt.cpp`: `Sched` per worker (`thread_local Sched *W`), `Shared G`, one `std::mutex` (`g_mu`) taken through `Lk` / `SchedLock` only when `g_mt` (several workers run). `park()` drops the lock for the switch and takes it again on resume
  (safe: only the home worker can run the task). `make_ready` queues on `t->home` and nudges it (`hint` counter + eventfd when it sleeps; a spinning worker watches `hint`, so a wake costs no system call when the target is awake).
  Stealing takes tasks that have not started (never the root, never one with a deadline), highest level first, scanning at most 64 entries per queue. Deadlock detection (`all_quiet`) looks at every worker under the lock.
* `include/ylang/strict_task.hpp`, `src/strict_task_rt.cpp`: `SchedLock` at the start of every channel / select / mutex / rwlock / join / scope operation, `RcBase` counts atomic only when `g_mt`, `Atomic[T]` is `std::atomic<T>` (CAS loops for the overflow checks), `MutexBase::locked` atomic with a short spin before parking.
* `strict_rt.hpp`: `depth`, `soft_depth`, `stack_floor`, `try_regs`, `g_pend`, `gc_ticks/limit`, `gCurFile`, the clone/display positions, `nest_depth`, `disp_depth` and the slab free lists are `thread_local` (initial-exec).
* Not built in D177: per-worker registries for `DReg` / `CReg` (programs with destructors or cycles stay on one worker), the shared-bit refcount (not needed: see 10), per-object locks (built in 1.4: section 12), parallel `Task.each/map/fold` (1.3; widened in 1.4: section 14), migration of started tasks.
* The emitter bakes `mt-unsafe` into the flags of programs whose generated C++ mentions the VM bridge, big ints, destructor/cycle registries, `input`, `exit`, FFI (`mtUnsafeCode`).

## 10. Measured (this machine: 12 hardware threads, shared with two other builds, so the speedups are lower bounds)

Reference counts (script over `tests/transpile/bench/strict`, one thread running the program, best of 5; "atomic" = `YS_ATOMIC_RC` with a second live thread so libstdc++ counts are atomic, plus `Obj::rc` and `CellBox::rc` through `__atomic_*`):
linked_list 1.81x, object_tree 1.29x, string_list 1.21x, matrix_nested 1.05x, state_machine 1.07x, list_build_sum 1.06x, fib / method_calls / particles / lambda_apply / string_build 1.01 to 1.03x.
Note that `YS_ATOMIC_RC` alone changes nothing in a process without a second thread (libstdc++ checks `__libc_single_threaded`), and that `Obj::rc` and `CellBox::rc` are plain integers in every build.
Choice: pinned tasks keep every ordinary count non-atomic (no cost, no shared bit needed because no ordinary value is touched by two workers at once); only the runtime handles pay for atomics, and only while several workers run. An all-atomic count would cost up to 1.8x on object-chain code and is not built into the runtime.

Programs without `spawn` (strict benchmarks, old runtime against new, best of 15): 0.95x to 1.03x, no regression (`fib` 1.00, `object_tree` 1.00, `linked_list` 0.98, `collatz` 1.03, `errors` 1.00).
Runtime micro benchmarks, one worker (`tests/native_rt/run.sh`): yield 39 ns to 43 ns per yield, spawn+run+join 109 ns to 125 ns, channel ping-pong 109 ns to 111 ns, `task_tick` unchanged (1.3 ns). Programs that spawn, one worker (`bench.sh`, old runtime / new runtime): par_map 1.040 s / 1.027 s, pipeline 0.159 s / 0.161 s, spawn_only 2.03 s / 2.04 s.

Several workers (`tests/native_rt/bench.sh`, 1 worker against 12):

| program | 1 worker | 12 workers | speedup |
|---|---|---|---|
| par_map (24 CPU-bound tasks) | 1.027 s | 0.233 s | 4.40x |
| pipeline (3 stages of tiny messages) | 0.161 s | 0.279 s | 0.58x |
| mutex_contention (8 tasks, 160k lock/unlock) | 0.006 s | 0.244 s | 0.02x |
| spawn_only (100k tiny tasks) | 2.035 s | 2.455 s | 0.83x |
| no_spawn | 0.061 s | 0.062 s | 0.99x |

CPU-bound tasks scale; message- and lock-bound programs lose to the single worker because every operation takes the one scheduler lock and a hand-off to a task on another worker costs a wake-up. Follow-ups, in the order they would pay: per-object locks for
channels (the lock is the bottleneck of `pipeline`), a spin-then-park mutex that parks only after the holder is known to be descheduled, putting the child on its parent's worker when the parent is about to wait for it (the `spawn` + `join` pattern), a lighter `spawn` (the stack
slot is `madvise`d beyond 1024 free slots). Use `--workers=1` for such programs until then.

Tests: `tests/native_rt/run.sh` (plain, portable, tsan, asan; 8 runtime and 10 strict-layer multi-worker tests) clean under ThreadSanitizer; `tests/native_rt/stress.sh tsan 4` (45 programs x 4 rounds x 5 worker counts, the runtime files instrumented too) and `stress.sh asan 3`: no race, no hang, no crash, same lines as one worker.

## 11. Placement and stealing (Concurrency 1.3)

Measured first (D177 numbers above): under 12 workers against 1, `pipeline` 0.58x, `mutex_contention` 0.02x, `spawn_only` 0.83x. The cause is the placement of section 3: a spawned task went round robin to another worker, so every
tiny task, every channel hand-off of a pipeline and every contender of a hot mutex crossed workers. What changed in `src/task_rt.cpp` (nothing in the strict layer):

* **A child starts on its parent's worker** (`spawn` no longer round robins). `Task::born` records when it was spawned (real clock, several workers only).
* **steal()** takes a task that has not started only when it has waited `steal_age_ns()` (10 ms, `YS_STEAL_US`); a worker that finds only younger tasks spins until the youngest-but-closest one is old enough (`Sched::young_wait`), then looks again.
  An idle worker that takes one passes the news on: it nudges one more idle worker if the victim still has tasks queued.
* **kick_idle()**: the running worker, at a preemption turn (`tick_slow`) and before every switch-in, looks at the front of its queue; an unstarted task older than the steal age wakes one idle worker (nudge). Without it a worker busy with one task
  never told the sleeping workers that the rest of a batch was waiting.
* **pick()**: while the front of the queue is a task that has not started (younger than `YS_LOCAL_US`, 2 s; 200 ms before Fixes 15) and the back is a started one (the task that just yielded or was woken), the worker takes the started one. Without it the worker that spawned a
  batch starts every task of it itself, one per preemption turn, and they are all pinned to it before any other worker looked (tasks never move once started). The price: a task that waits behind a CPU-bound started task on a busy worker starts up to 2 s late. (With 200 ms, 8 CPU-bound tasks of 0.37 s each took 2.6 s on 2 workers instead of 1.5 s: at 200 ms the first worker started the rest of the batch itself, one per turn, and they stayed pinned there while the second worker ran one task; with 2 s the second worker steals them one by one as it frees up.)
* Not built in 1.3, with reasons (1.4 built the first two, section 12): per-object channel / mutex locks (a wake from another worker needs the home worker's queue and the park protocol that drops the global lock at the switch), a same-worker channel fast path (one would have to know that no task of another worker holds the channel), a "single worker until the first steal" mode (a task parked inside a `SchedLock` scope when the flag flips would resume unlocked; still not built).

Measured with `tests/native_rt/bench.sh` (12 hardware threads, the machine shared with two other agents and load average 8 to 10, so speedups are lower bounds; 1 worker against 12, best of 3):

| program | 1 worker | 12 workers, D177 | 12 workers, now | speedup now (D177) |
|---|---|---|---|---|
| par_map (24 CPU-bound tasks) | 1.11 s | 0.233 s | 0.268 s | 4.15x (4.40x) |
| par_each_map (Task.map / fold / each over 4000 elements) | 0.84 s | no parallel version | 0.174 s | 4.80x |
| pipeline (3 stages of tiny messages) | 0.172 s | 0.279 s | 0.191 s | 0.90x (0.58x) |
| mutex_contention (8 tasks, 160k lock/unlock) | 0.007 s | 0.244 s | 0.013 s | 0.50x (0.02x) |
| spawn_only (100k tiny tasks) | 2.17 s | 2.455 s | 2.39 s | 0.91x (0.83x) |
| no_spawn | 0.065 s | 0.062 s | 0.065 s | 1.00x |

The goal "no worse than 1 worker" is met only by `no_spawn`: the three message / lock / spawn programs are at 0.9x, 0.5x and 0.9x. What is left is the cost of the scheduler lock that exists whenever several workers run (a channel operation takes it twice),
not hand-offs. Use `--workers=1` for such programs. The effect of the policy on latency is the 2 s above and the 10 ms before a batch spreads: a batch of 24 tasks of 1 ms each runs on one worker for its first 10 ms.

### Parallel Task.each / map / fold (native)

`ys::tk::task_each/map/fold` (`include/ylang/strict_task.hpp`): with `ys::workers() > 1`, called from a task, `n >= 2` and a function the emitter marked `pure` (a lambda with an empty capture list) or a trivially copyable closure, the list is cut into
`min(workers, n)` chunks, each a `ys::spawn` of its own that the caller joins in order before it returns (`task_join_chunks`: the first failure in order is rethrown after the others were cancelled and awaited, with the shield on, because they read the caller's `items`).
`map` writes one result vector per chunk and concatenates; `fold` folds every chunk from `init` and combines the partials in order with the combine function. Anything else, one worker and `--deterministic` run the plain loop.

## 12. Per-object locks (Concurrency 1.4, D185)

D181 measured the global scheduler lock as the cost that was left of `pipeline`, `mutex_contention` and `spawn_only`. 1.4 replaces it on the hot paths. The lock order is **ObjLock, then the scheduler lock**; a task never takes an ObjLock while it holds the scheduler lock (the
two places that look at a parked task from under the scheduler lock, cancel and the timers, do not touch object lists: see "who owns a wake" below).

* **`Channel`: an `ObjLock` of its own** (`ChanBase::mu`, a spin lock: `include/ylang/task_rt.hpp`; taken only while several workers run, like `SchedLock`). It guards the queue, the counters, the `closed` flag and the three wait lists (`sendq`, `recvq`, `ackq`, whose `WaitList::olk`
  points at it) and the channel's list of waiting selects. `send` / `recv` / `try_*` / `close` / `len` take it and nothing else: an operation that neither parks nor wakes never touches the scheduler lock. A wake (`wake_one`) of a task that is parked on a plain wait *on the waking
  task's own worker* takes no lock either (see "same worker" below). A park gives back every ObjLock it holds (`block_on_ols`: the locks are dropped at the switch and taken again, in address order, when the task resumes) and the Info bookkeeping of the DeadlockError text uses atomics, so a plain
  channel wait takes the scheduler lock zero times.
* **`select`** takes the locks of all its channels (sorted by address, duplicates once), looks at the cases, fires the chosen one with the `*_locked` variants of `recv` / `send` (the case was ready, a send case on a rendezvous channel has its receiver waiting, so nothing blocks), and parks with all of them given
  back. Its own wait list is a scheduler-lock list (a notifying channel wakes it from under that channel's lock only).
* **`Mutex`: no lock in the uncontended case.** `lock()` is one compare-and-swap of `locked`, `unlock()` one exchange; `unlock()` then reads `waiters` (seq_cst on both sides: a task that saw the lock held has counted itself before it looked) and takes the scheduler lock only when it is not zero, to wake the first parked
  waiter. The slow path (`lock_slow`: spin, cycle search, park on `q`) is the old code under the scheduler lock. With task priorities in use (`g_prio_used`) both go the slow way (inheritance needs the lock).
* **Who owns a wake.** A parked task is claimed by a compare-and-swap of its state (`BLOCKED` / `SLEEPING` / `IOWAIT` to `READY`): the waker, the timer, a cancel and the deadlock search can all try at once and exactly one wins. The winner queues the task. A task that is woken by a timer or a cancel is still in
  the wait list of its channel: it takes itself off when it resumes (it holds the channel's lock again by then), and a waker that pops a task it can no longer claim goes on to the next waiter. A task declares itself blocked with a seq_cst store and looks at its cancel flag once more; a cancel that saw it running only set the flag.
* **Same worker.** `make_ready` of a task whose home worker is the calling thread's puts it on a private list (`Sched::lrq`) that only that worker touches while it runs; the scheduler loop moves it to the run queue at its next decision (`pick`). A hand-off between two tasks of one worker (the common case of a
  pipeline and of `spawn` + `join`, since a child starts on its parent's worker) therefore costs no lock and no atomic. Spawned tasks still go to the shared queue at once (thieves must see them).
* **Kept on the global lock, and why.** `RwLock`: its state (`readers`, `writer`, the waiter queue) is read by the deadlock search under the scheduler lock, a hand-off grants the lock to a chosen waiter, and it is not the hot path of any benchmark; `Task` join / scope end / `cancel`: they are task-handle state shared with the
  Info registry and the cancel logic; spawn, the run queues, timers, I/O waits, the Info registry (`infos()`), priority inheritance: scheduler state. `Atomic[T]` never had a lock.
* **The scheduler lock is a spin lock** now (test-and-test-and-set with a pause, a yield after a few hundred looks; its sections are a few dozen instructions). With `std::mutex`, 100,000 tiny tasks made 800,000 futex calls (the other 11 workers fell asleep on the lock and woke each other through the kernel).
* **Stealing.** A thief takes tasks only when the moving average of the tasks that ended (first run to end, one task in eight is timed) is above `YS_STEAL_MIN_US` (default 50 us), or when none has ended yet: 100,000 tiny tasks spawned in a loop are all "old" after 10 ms because their spawner is busy spawning, and twelve thieves that fight it for the lock run them slower than the spawner alone.
  The age of a task uses the kernel's coarse clock (resolution 1 to 4 ms, a few ns per read).
* **Also in 1.4:** the scope that holds the tasks of a block erased a finished task from its list with a linear `std::remove` (100,000 tasks in one list made `spawn_only` quadratic: 2.0 s on one worker); a swap with the last entry makes it O(1) (0.23 s). A thief takes a batch (at most 32, at most half of
  the old unstarted tasks) from the **front** of the victim's queue, where the old ones are, in one lock hold (it scanned 64 entries from the back, which hold the youngest, and took one task per lock hold). Polling for I/O no longer queues tasks while it holds no lock.

## 13. OS threads for `Thread.start` (Concurrency 1.4, D185)

Native `Thread.start(f, args)` / `Thread.start<<...>>: { ... }` is a real OS thread (`ys::spawn_thread`). The VM keeps it a task (one worker).

* One `Sched` per thread, not in the pool (`Sched::solo`): its thread runs the thread's task and the tasks that task spawns, and ends when they are all done; the `Sched` (with its stack pool) is kept and reused by the next `Thread.start`. A long C call or an OS sleep inside the thread blocks that thread only.
  The thread's task is a task like every other: it sends and receives on channels, locks mutexes, joins and is joined, is cancelled, through the same lists and the same home-queue wake (a waker on another worker queues it on the thread's `Sched` and nudges its eventfd).
* **Pinned.** The thread's task and every task it spawns are `pinned`: nobody steals them, so a task of a thread never runs on a pool worker (its FFI handles stay with its OS thread); the thread's own loop never steals. `Task.each/map/fold` called inside a thread runs its chunks on the thread (they are its tasks).
* **When it is a thread.** The emitter bakes `threads` into the flags of a program that contains `Thread.start`. At run time: not under `--deterministic` (a task, reproducible as before), not in a program marked `mt-unsafe`. The scheduler lock is on from the start (`g_mt`) even with `--workers=1`, because a thread exists beside the pool.
  The pool size is the same as before (hardware threads, `--workers`, `YMM_WORKERS`).
* **FFI programs.** A program that calls C (`extern`) is no longer `mt-unsafe`: it gets the flag `ffi`, which keeps its *pool* at one worker (a C library is not known to be thread safe; the pool would call it from several threads) and lets its `Thread.start` threads be OS threads. So the one thing an FFI program can
  do in parallel is what the owner asked for: a thread that blocks in a library call. `YS_WORKERS_NOTE=1` prints a note when `--workers` asked for more.
* **Pinning of FFI handles.** In the VM an `extern` block that runs in a `Thread.start` thread (or in a task that thread spawned) binds its own functions to that thread; calling one from another thread raises `ThreadAffinityError` (a child of `FFIError`, E0076). A block outside any thread is not pinned. Natively `extern` blocks
  are top level and are bound at program start on the main thread (a block inside a function is refused by the native backend), so no native handle can be pinned and the error cannot happen there.
* The thread's end is part of `run()`: the program ends when the root and every task, thread tasks included, are done; a thread stuck in a C call keeps the program alive (as `Thread.join` at the end would).

## 14. Parallel `Task.each` / `map` / `fold`, captures (Concurrency 1.4, D185)

Built in 1.3 for lambdas with an empty capture list. Now also for lambdas whose captures are only scalars (`int`, `float`, `bool`, `str`, fixed-width numbers) that they read: each chunk holds its own copy of the closure, so copying the captured scalars is invisible. A `@const x` capture of a scalar is read from the caller's variable (the
caller waits in the call). A capture of a list, dict, object, cell, or an `@x` that the lambda can write, keeps the plain loop. The emitter decides (`scalarCaps` in `src/transpiler/strict_emit_conc.cpp`) and passes `pure`.
* `fold`: the D183 rule "init is applied once" is kept in its effect (the result equals the VM's), but the implementation changed. A chunk after the first started from its first element, which is wrong for a fold function that is not `acc + x` (`acc + g(x)` gave 33935 on 12 workers and 11982 in the VM: `tests/native_rt/bench/par_each_map` was
  printing different lines). Now every chunk is folded from `init` and the partial results are combined in order, which equals the sequential fold when `combine(init, init) === init` (checked once before the split: a sum starting at 0, a product at 1, `""` for concatenation, `max` of non-negative values); any other `init` (a sum that starts at 100) runs the plain loop, same result. A **float accumulator** is never split (re-association changes the rounding: the output must equal the VM's).
  `map` and `each` are as before. Test: `tests/concurrency/native/task_fold_init`, `task_fold_capture`.

### Measured in 1.4 (`tests/native_rt/bench.sh`; before = f3f7631d built in its own tree, after = this branch; best of 3 wall seconds; 12 hardware threads, the machine shared with other builds, so speedups are lower bounds)

| program | old 1 | old 2 | old 4 | old 12 | new 1 | new 2 | new 4 | new 12 | 12 / 1 old | 12 / 1 new |
|---|---|---|---|---|---|---|---|---|---|---|
| mutex_contention | 0.006 | 0.012 | 0.013 | 0.013 | 0.005 | 0.007 | 0.007 | 0.007 | 0.46x | 0.63x |
| mutex_heavy | 0.035 | 0.220 | 0.410 | 1.444 | 0.021 | 0.050 | 0.102 | 0.215 | 0.02x | 0.10x |
| no_spawn | 0.063 | 0.063 | 0.064 | 0.063 | 0.063 | 0.064 | 0.064 | 0.063 | 1.00x | 1.00x |
| par_capture | 0.563 | 0.563 | 0.564 | 0.558 | 0.557 | 0.434 | 0.235 | 0.131 | 1.01x | 4.24x |
| par_each_map | 0.833 | 0.706 | 0.379 | 0.177 | 0.834 | 0.711 | 0.379 | 0.201 | 4.71x | 4.15x |
| par_map | 1.059 | 0.553 | 0.488 | 0.258 | 1.081 | 0.557 | 0.374 | 0.261 | 4.10x | 4.15x |
| pipeline | 0.168 | 0.184 | 0.184 | 0.184 | 0.166 | 0.172 | 0.173 | 0.173 | 0.91x | 0.96x |
| spawn_only | 2.094 | 2.266 | 2.319 | 2.331 | 0.250 | 0.311 | 0.316 | 0.326 | 0.90x | 0.76x |

Reading it: `old N` / `new N` are N workers (`YMM_WORKERS=N`); the last two columns are the 1 worker time divided by the 12 worker time (above 1 is a speedup; the goal was "not below 1" for everything that is not CPU bound).

* `par_map`, `par_each_map`, `par_capture` (CPU bound): 4.1x to 4.2x on 12 workers, kept; `par_capture` (lambdas with scalar captures) did not scale at all before (1.0x). The output of `par_each_map` is now the same for every worker count (before: 33935 against 11982, see section 14).
* `pipeline` 0.91x to 0.96x, `no_spawn` 1.00x: the work is serial or absent; the rest is the cost of being thread safe.
* `mutex_contention` (a 4 ms program: 8 tasks, 160,000 lock / unlock) 0.46x to 0.63x: the gap is about 3 ms, the two atomic operations of every lock / unlock pair (about 15 ns each pair) that the plain stores of the one-worker path do not pay.
* `mutex_heavy` (the same with 1.6 million operations) 0.02x to 0.10x: eight tasks on twelve workers fight over one cache line (about 130 ns per lock against 12 ns on one worker). A program whose whole work is one hot mutex is serial; more workers can only lose. `--workers=1` is the answer for it.
* `spawn_only` (100,000 tiny tasks): the time on one worker fell from 2.1 s to 0.25 s (the quadratic scope list); on 12 workers it is 0.33 s, 0.76x of the one-worker time (0.90x before, but of a time 8 times larger). Every spawn, finish and scheduling decision takes the scheduler lock, and libstdc++'s `shared_ptr` counts are atomic as soon as a second thread exists.

## 15. One worker until the pool pays (Concurrency 1.4.1, D192)

D185 left `spawn_only` (100,000 tiny tasks) at 0.76x on 12 workers against 1, `pipeline` at 0.96x and `mutex_contention` at 0.63x: once a second thread exists every spawn, task end and scheduling decision pays for the scheduler lock, and libstdc++ `shared_ptr` counts turn atomic. 1.4.1 makes a program of tiny tasks never start the pool.

* **The pool and the locks start together, late.** With `--workers=N` (N above 1) and no `Thread.start`, `run()` leaves `g_mt` false and `Sched`-0 alone runs everything (`Shared::lazy`). Pool threads, `g_mt`, the scheduler lock and atomic counts begin when `start_pool_threads()` runs. It runs only on worker 0, between two tasks (in `loop()`), never from another thread (the D185 watchdog thread is not armed in this mode: a thread cannot stop worker 0 at a safe point). Programs with `Thread.start` keep the old eager start (`g_mt` from the first instruction).
* **Trigger** (`lazy_wants_pool()`): a task that has not started waited at the front of the queue for the steal age (10 ms), and (a) a task that ended was long: the moving average of the timed tasks (the first 16 started, then one in eight) is at least `YS_STEAL_MIN_US` (50 us), or (b) no task has ended since the first one started a steal age ago (CPU-bound tasks that run on). It is looked at at a preemption turn (`tick_slow`, which sets `flip_wanted` and yields) and, when a task that ended was long, at every switch-in. Tiny tasks end at once, their average stays under 50 us, the condition never holds.
* **`pick()` while the pool is off**: the D183 rule (take the task that just yielded before an unstarted one, so a batch stays stealable) holds only for a task that gave up the worker by `yield` (`Task::yielded`, not one that was woken from a wait: a `join` loop made it a ping-pong), only while the front is younger than the steal age, and not once the tasks that ended are known to be tiny.
* **Scopes that took no lock.** A task can be parked inside a `SchedLock` / `Lk` scope when the pool starts (a channel wait, a join, a mutex wait: nothing was locked, the lock was off). While `g_mt` is false each such scope counts itself in the per-thread `g_vdepth` (a parked task keeps its own count: `park()` saves and restores it). When the task resumes after the pool started, `park()` takes the scheduler lock for it (as it would have held it), and the scope whose end brings the count to 0 lets it go (the destructors of `SchedLock` and `Lk`). `ObjLock`s need nothing: the parked task takes them again at resume (`park(ls)`), and its guard unlocks them.
* **Not built, with the reason: a per-worker queue lock.** The ruling asked for one. With the pool off, a program of tiny tasks takes no lock at all (the measurement below: 1.00x), and a program whose tasks outlast a hand-off pays for the scheduler lock once per spawn, which the measurements of D185 show is under 1 % of a task that long. Splitting the run queue lock would touch `steal`, `kick_idle`, `nudge`, the deadlock search and every `all_quiet` look, for a gain nothing measures; it stays an open item (`docs/longtail.md`).
* **Cost.** Programs with `--workers=1` are unchanged except one extra counter increment per scope (about 1 ns). A program that starts the pool loses the first steal age on one worker (10 ms; a batch of tasks that never tick starts the pool only when one of them ends, so `Task.map` over 2 chunks on 2 workers runs serially: 1.0x, D185 had 1.28x).
* Tests: `tests/native_rt` `mt_lazy_tiny` (30,000 tiny tasks: `g_mt` stays false, worker 0 did all), `mt_lazy_flip` (blocked tasks parked in channel and wait-list scopes while the pool starts; they resume, finish and release). `stress.sh` runs every other run with `YS_STEAL_US=0 YS_STEAL_MIN_US=0` (the pool starts at the first chance), otherwise the small programs end before it starts.

### Measured in 1.4.1 (best of 3 wall seconds, `YMM_WORKERS=N`; 12 hardware threads, the machine shared with other builds; both columns built the same way, `--emit-cpp` + `c++ -O2`, against the 1.4 runtime (base 75d16aa7) and this one)

| program | base 1 | base 2 | base 4 | base 12 | new 1 | new 2 | new 4 | new 12 | 12 / 1 base | 12 / 1 new |
|---|---|---|---|---|---|---|---|---|---|---|
| mutex_contention | 0.005 | 0.007 | 0.007 | 0.007 | 0.004 | 0.004 | 0.004 | 0.004 | 0.71x | 1.00x |
| mutex_heavy | 0.019 | 0.107 | 0.166 | 0.212 | 0.018 | 0.044 | 0.069 | 0.069 | 0.09x | 0.26x |
| no_spawn | 0.061 | 0.060 | 0.060 | 0.060 | 0.058 | 0.057 | 0.058 | 0.059 | 1.02x | 0.98x |
| par_capture | 0.539 | 0.419 | 0.219 | 0.109 | 0.508 | 0.505 | 0.262 | 0.121 | 4.94x | 4.20x |
| par_each_map | 0.750 | 0.643 | 0.342 | 0.179 | 0.749 | 0.748 | 0.388 | 0.186 | 4.19x | 4.03x |
| par_map | 0.981 | 0.520 | 0.276 | 0.187 | 0.965 | 0.519 | 0.276 | 0.187 | 5.25x | 5.16x |
| pipeline | 0.156 | 0.165 | 0.163 | 0.162 | 0.156 | 0.155 | 0.154 | 0.155 | 0.96x | 1.01x |
| spawn_only | 0.231 | 0.295 | 0.296 | 0.297 | 0.231 | 0.230 | 0.236 | 0.239 | 0.78x | 0.97x |

`spawn_only`, `pipeline` and `mutex_contention` are now at 0.97x to 1.01x (goal 0.95x): the pool never starts. The CPU-bound programs scale as before at 4 and 12 workers; at 2 workers `par_capture` and `par_each_map` are serial (their chunk tasks never tick, so the pool starts only when the first one ends and nothing else is left to share). `mutex_heavy` (one hot mutex, accepted) is 0.26x instead of 0.09x.

## 16. File I/O, library waits and thread children (Concurrency 1.5, D195)

* **`wait_fd_for(fd, events, timeout_ns)`** (`src/task_rt.cpp`): `wait_fd` with a deadline. The task is in `IOWAIT` and also has a timer entry (`Task::io_timed`, `tkey`). Whoever claims the task removes the other registration: `finish_wake` (a wake, a cancel, the `YS_IO_POLL` poller) erases the timer, the epoll poller erases it before `make_ready`, `fire_timers` takes the descriptor out of epoll / the poll list and counts `io_waiters` down. Returns 0 when the time ran out. Test: native_rt `fd_timeout`.
* **Hook for libraries and the file layer in native tasks.** `g_concNative` (`include/ylang/conc_hook.hpp`, defined in `src/conc.cpp`, filled by `run_main`): `can_yield()` is "inside a task, not `--deterministic`", `wait_fd()` polls once and then parks with `wait_fd_for`; a `Cancelled` becomes the `CancelledError` / `DeadlineError` of the task. `concCanYield` / `concWaitFd` / `concWaitFdFor` try it first, then the VM's own scheduler.
* **`concOffload` / `concFileOp`** (`src/conc.cpp`): up to four detached helper threads on a queue; a job has a pipe, the helper writes one byte *and then* sets `done` (after `done` the caller closes the pipe and descriptor numbers are reused: found by TSan), the task parks on the pipe through the hook. An exception of the job is stored and rethrown in the task. A cancel waits for the job to end, then is raised. `FileObject::busy` makes a second task wait for the stream (`concFileWait`, a 1 ms timer wait on a pipe that is never ready: works in the VM and natively).
* **Why the gate stays.** A native program that uses `ys::V` (a library object, `call_func`, `call_mod`, `mcall`) is `mt-unsafe` and runs on one worker. A bridge lock would serialise the calls (`instance_call`, `call_mod`, `call_method`, `call_func`, `module_ns`, `construct_instance`, `from_double`/`int_of`, `vec_ord`) and be dropped around a parked wait (a task never changes worker after it started, so a per-thread depth would do), but 227 declarations in `strict_rt.hpp` take or return a `V`, `Interpreter` and its caches keep state between calls, `run_exit_destructors` / `DReg` are in every program that holds a library object, and a callback from a library into y-- code (`Regex.replace_with`) would hold the lock while the callback ticks. That audit was not done: lifting the gate is the open item.
* **Thread children.** `Task` children of a `Thread.start` thread are unpinned (`G.pin_children`, set only by the `ffi` flag); `steal()` already scanned solo workers' queues. ThreadAffinityError identity moved from the OS thread to the task (`Info::thr_id`, copied from the spawner), so a stolen child is still "its thread" (the VM's rule). Measured: `thread_children` (24 CPU-bound tasks spawned in one thread) 0.575 s on 1 worker, 0.228 s on 12 (2.5x; before, the children never left the thread: 1.0x).
* **Not built:** a per-object `RwLock` and a join off the scheduler lock (below, `docs/longtail.md`).
* **Two long tasks (found after 1.4.1).** With exactly two CPU-bound tasks that never block, the pool never started: the tick (`tick_slow`) found the unstarted second task old enough and set `flip_wanted`, but the loop then *picked* that task first and only afterwards tested "is an unstarted task waiting" (the front was the started one), so both ran on worker 0 (0.91 s on 1, 2 and 4 workers; eight tasks were fine because the front stayed unstarted). Now the tick also sets `flip_now` and the loop starts the pool before `pick()`: the second task is still unstarted, the pool exists, an idle worker takes it. `bench/two_tasks` (two tasks of 0.22 s): 1 worker 0.449 s, 2 / 4 / 12 workers 0.24 / 0.25 / 0.26 s (before: 0.458 s for every count); `spawn_only` unchanged (0.255 s at 1 and 12 workers, 1.0x). Test: native_rt `mt_two_long`.
* **A huge `--task-budget`** stopped the tick that starts the pool (budget 2,000,000,000: no tick in a run of a few seconds, so no pool: the slowdown the book agent measured). While the pool is off the budget is capped at 100,000 loop turns (about 0.2 ms of work); after the pool starts the configured budget applies. With the cap, budget 2e9: 0.435 / 0.231 / 0.234 s for 1 / 2 / 3 workers.


## 17. Native integration N2 (D197): the bridge on several workers

**Inventory** (`ymm --emit-cpp` over tests/strict/native 1088 programs, the strict_examples native-yes rows 2547, tests/concurrency/native + ch17 49; the old gate looked at `ys::` names in the emitted C++; a program counts once per trigger it contains, whether or not it spawns tasks):

| trigger (old gate) | tests/strict/native | strict_examples | now |
|---|---|---|---|
| `V` (any bridge use; `V::of` 251/420 programs, `V::str` 78 in the corpus) | 251 | 451 | lifted: `mt-bridge`, bridge lock |
| `call_func` (typeof 198, `__format__` 88, int, input, sum, length, max, min, list, range ...) | 202 | 259 | lifted (lock) |
| `Memo` (object copies) | 495 | 365 | lifted: pure native |
| `Dict` / `Set` | 287 / 112 | 179 / 53 | lifted: pure native templates |
| `IOwn` / `I` / `Num` / `big_*` (bigints) | 123 / 62 / 121 / 48 | 64 / 46 / 34 / 8 | lifted: private values, no lock |
| `ErrObj` | 48 | 43 | lifted: pure native |
| `DReg` + `run_exit_destructors` (classes with `__destruct__`) | 47 | 48 | lifted: per worker registries |
| `exit_program` | 8 | 45 | KEPT (`mt-unsafe`): see below |
| `call_mod` (Math 105, Os 101, Process 23, FileStream 21, Random 16, Time 16, Regex 12, System 12, Events 10, Itertools 7, Encoding 6, Hash 5, Collections 4, Serial 3, Json 2, Csv 2 programs) | 27 | 88 | lifted (lock) |
| `call_method` (library objects) / `Vec` / `Bytes` / `tl_new` | 31 / 9 / 6 / 3 | 40 / 23 / 1 / 15 | lifted (lock) |
| `CReg`, `gc_poll`, `gc_tick` | 4 | 4 | lifted: per worker |

Every stdlib module in the `call_mod` row is reached through the bridge (no typed native twin that avoids it); the typed natives (strings, lists, math operators, Atomic...) never used it.

**Mechanism.**
* VM per-task state is per OS thread: `g_hot`, `g_taskCtx`, `g_cloneDunders`, `g_transferCopy`, `g_shareInstances` are `thread_local` (`YLANG_VM_TLS`, not MSVC), so every VM heap object is linked into the collector list of the thread that makes it, and a value never crosses workers (transfer rules). `g_envShape` is a relaxed atomic counter (fetch_add once `g_vmMt`), `g_classEpoch` an atomic. The VM's cycle collector is off while a native program runs several threads (`g_vmGcOff`: it marks from one thread's roots): cyclic VM garbage of a multi-worker program is not collected. ABI version 3 (libraries must be rebuilt).
* One bridge lock (`ys::bridge`, `YS_BRIDGE` in `src/strict_rt.cpp`) is taken by every entry that can run interpreter or library code (call_method / call_func / call_mod / module_ns / construct_instance / binop / vm_* / enforce_spec / vec_* / tl_* / bytes_* / `V::str` / `as_s` of heap values) and by freeing or copying a heap `V`. Recursive per thread. `bridge::Release` gives it back around the library wait hook (`native_wait_fd`) and around a callback into y-- code (`V::native`), so a task parked in `Socket.accept()` holds nothing and y-- tasks run on all workers. `bridge::g_on` is set by `run_main` when workers != 1 or the program has `Thread.start`; before that each guard is one bool test.
* Emitted flags: `mt-bridge` (reaches the VM: lock needed; on MSVC this keeps one worker since the VM state stays global there) and `mt-unsafe` (only `exit()`).
* Destructor / cycle registries are per worker (`RegSet`, mutex per set), sequence numbers `(counter << 8 | worker)`, finished workers' survivors are swept by the root after the join (`sweep_ended_workers`).
* Bigints take no lock: they are private values on thread-local VM state and `EvaluateConstBinary` on integers reads no shared state (the D183 mutex is gone).

**Kept.** `exit()` keeps a program on one worker: it must run the destructors of objects held by other running workers, and cannot stop them.

**Measured** (this machine, 12 hardware threads, shared with other builds; base = 2930a0ad built the same way, `tests/native_rt/bench.sh`, best of 3).
* VM, single thread, `perf stat` instructions: call_loop 4067 / 4062 M (base / N2), field_read 1885 / 1888, general_fib 4103 / 4096, general_loop 10942 / 10942, list_sum 2250 / 2250, dunder_add 7040 / 7026, builtin_methods 16862 / 16868: equal. The first version of the thread_local state (general-dynamic TLS model: a `__tls_get_addr` per function in libylang_core.so) cost +1.1 % / +1.6 % instructions on dunder_add / builtin_methods; `YLANG_VM_TLS` is now `initial-exec` on Linux (one `%fs` load), which made them equal.
* Native bench, 1 worker vs 12 workers (base column = base ymm, one worker): no_spawn 0.070 / 0.068 / 0.067 s, spawn_only 0.249 / 0.246 / 0.250, pipeline 0.163 / 0.164 / 0.164, par_map 1.134 s (1) / 0.318 (12) 3.6x, par_each_map 3.6x, par_capture 3.7x, two_tasks 1.9x, thread_children 2.1x, mutex_contention and mutex_heavy as in base (0.005 and 0.096 s at 12 workers in both).
* New row `bridge_mixed` (2 tasks that call Hash / Json through the bridge + 4 CPU-bound tasks): base ymm (the program was `mt-unsafe`: one worker) 1.58 s, N2 1 worker 1.56 s, N2 12 workers 0.48 s (3.2x; the bridge calls serialise, the CPU tasks do not).
* `tests/concurrency/socket_native.sh`, mixed program: output equals the VM, 4 workers 2.0x faster than 1.

**Found on the way, fixed: two chunks of `Task.map` stayed serial (book agent, 2930a0ad).** `examples/ch17/native_par_map` took 1.01 s on 1 and on 2 workers, 0.52 s on 4. A chunk body is `for i in lo..hi: f(items[i])` and `f` here is a leaf with a counted loop, which has no tick: the scheduler never got a chance to start the pool or let the idle worker take the second chunk (two plain spawned tasks spread because their *own* loops tick). The chunk loops of `Task.each / map / fold` now call `ys::chunk_poll()` after every element (at most one `tick_slow` per millisecond, a coarse clock read otherwise): 1.01 / 0.54 / 0.29 s on 1 / 2 / 4 workers (`par_capture` the same); spawn_only 0.268 s on 1 vs 0.277 s on 12 workers (0.97x). `--task-budget=2000000000`: the slowdown on 2 workers could not be reproduced after this (two_tasks 0.23 s with and without it; par_map 0.52 s on 2), it was the same missing tick.

**Library objects across workers.** Cannot happen: a task capture by copy (`native task capture of 'srv' ... a Socket.Socket is not held by native tasks yet`), by `@` (S0048 transfer-reference), as a `spawn` argument and a top-level initialiser that calls a library are all refused at compile time. A `V` therefore stays on the worker that made it (the per-thread collector list relies on that). Callbacks: `tests/concurrency/native/bridge_callbacks.ymm` (vector select / map and a sort comparator as y-- lambdas called from VM code, 4 tasks, TSan and ASan stress clean, VM output equal). `Regex.replace_with` has no strict signature yet, so it cannot be called from a native strict program.

**Lock-free built-ins.** `call_func` of `int float string bool abs round chr ord divmod clamp __format__` with scalar arguments and `typeof` / `length` of non-object arguments take no bridge lock (the function value is cached per thread; first use takes the lock).

**RwLock, join (step 4): measured, not built.** New bench `rwlock_read` (12 tasks, 400,000 `read()` each on ONE RwLock): 0.08 s on 1 worker, 0.70 s on 4, 1.10 s on 12 (user time 9.5 s): the readers contend on one lock. A per-object lock would not change that for a single hot lock (one lock either way); only an atomic reader count would, and that loses the identity of the readers that the deadlock search and priority inheritance read (`readers` holds the Infos), so a writer waiting on fast-path readers could not report a cycle. Design if the owner wants it: fast path `nrd` (seq_cst fetch_add) + `slow` flag set under the scheduler lock by the first writer/waiter (Dekker pattern: reader backs out when it sees `slow`; the writer waits for `nrd == 0`), readers register in a per-task private list so a waiting writer finds them through the task registry. `join` stays on the scheduler lock: spawn_only is at 0.97x of one worker.

**Not done (ranked).** the RwLock reader fast path (design above); `sum` / `max` / `min` / `sorted` of scalar lists without the lock; `exit()` from a task with other workers live (kept `mt-unsafe`). TSan sees only strict_rt.cpp and the headers (the VM inside libylang_core.so is not instrumented).
