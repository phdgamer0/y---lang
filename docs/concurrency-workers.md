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
* **`Thread.start`** is a task (D175): with several workers it may run in parallel with its starter, which is what a thread is for, and it is joined at scope exit like
  every task. Decision for the owner: a dedicated OS thread per `Thread.start` is *not* built: the pool already is the OS threads, and a long blocking call in a
  `Thread.start` task would block its worker (the same as any task). FFI affinity (`ThreadAffinityError`) remains pinned to the starting worker: an FFI handle records its
  worker id; with pinned tasks a task never moves, so the check is "same worker id", and a handle opened in one task used from a task of another worker raises it.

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
* Not built: per-worker registries for `DReg` / `CReg` (programs with destructors or cycles stay on one worker), the shared-bit refcount (not needed: see 10), per-object locks (one global scheduler lock, see the numbers), parallel `Task.each/map/fold`, migration of started tasks.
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
* Not built, with reasons: per-object channel / mutex locks (a wake from another worker needs the home worker's queue and the park protocol that drops the global lock at the switch; the placement change removed most cross-worker traffic of these programs, what is left is the
  uncontended lock cost), a same-worker channel fast path (one would have to know that no task of another worker holds the channel; a task cannot know that without a shared-bit count), a "single worker until the first steal" mode (a task parked inside a
  `SchedLock` scope when the flag flips would resume unlocked).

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
